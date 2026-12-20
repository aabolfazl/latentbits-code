// Regular files and non-blocking I/O: epoll refuses them and O_NONBLOCK is ignored. Two ways out: a helper thread
// that sleeps instead of us, and io_uring.
// Usage: ./files DIRECTORY   (a directory on a real disk filesystem; a 256 MB file is made there and removed)
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <liburing.h>
#include <random>
#include <string>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <thread>
#include <vector>

#include "common.hpp"

using microseconds = std::chrono::duration<double, std::micro>;
static auto now() { return std::chrono::steady_clock::now(); }

static long sleeps() {  // how often this thread gave the CPU away to wait for something
    rusage usage{};
    check(getrusage(RUSAGE_THREAD, &usage), "getrusage");
    return usage.ru_nvcsw;
}

static double middle(std::vector<double> values) {
    std::ranges::sort(values);
    return values[values.size() / 2];
}

static void make_cold(int fd) { check(-posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED), "posix_fadvise"); }

static constexpr std::size_t block = 4096, blocks = 65536;

// What a database does to keep a write: put the bytes in the file, then wait until the disk really has them.
static void commit(int fd, const char* data, off_t where) {
    if (pwrite(fd, data, block, where) != static_cast<ssize_t>(block)) die("pwrite");
    check(fdatasync(fd), "fdatasync");
}

int main(int argc, char** argv) {
    const std::string path = std::string(argc > 1 ? argv[1] : ".") + "/cold.bin";
    constexpr int samples = 400;
    {
        const int out = check(open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0600), "create");
        std::vector<char> chunk(1 << 20, 'x');
        for (std::size_t i = 0; i < block * blocks / chunk.size(); ++i)
            if (write(out, chunk.data(), chunk.size()) != static_cast<ssize_t>(chunk.size())) die("write");
        check(fsync(out), "fsync");
        close(out);
    }
    const int fd = check(open(path.c_str(), O_RDWR | O_NONBLOCK), "open");
    check(posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM), "posix_fadvise");  // no read-ahead

    // ANCHOR: epoll
    const int ep = check(epoll_create1(0), "epoll_create1");
    epoll_event event{.events = EPOLLIN | EPOLLOUT, .data = {.fd = fd}};
    if (epoll_ctl(ep, EPOLL_CTL_ADD, fd, &event) < 0)
        std::printf("epoll_ctl on a regular file: %s\n", std::strerror(errno));
    // ANCHOR_END: epoll

    std::mt19937_64 random{42};
    const auto somewhere = [&] { return static_cast<off_t>(random() % blocks * block); };
    char buffer[block];

    // read(): opened with O_NONBLOCK, and the thread still sleeps until the disk answers.
    make_cold(fd);
    std::vector<double> blocked;
    int would_block = 0;
    const long before_read = sleeps();
    for (int i = 0; i < samples; ++i) {
        const auto start = now();
        if (pread(fd, buffer, block, somewhere()) < 0) ++would_block;
        blocked.push_back(microseconds(now() - start).count());
    }
    std::printf("pread with O_NONBLOCK: %d of %d said EAGAIN; the thread went to sleep %ld times; median %.0f us in the call\n",
                would_block, samples, sleeps() - before_read, middle(blocked));

    // The same for a write that has to reach the disk.
    std::vector<double> committing;
    const long before_commit = sleeps();
    for (int i = 0; i < samples; ++i) {
        const auto start = now();
        commit(fd, buffer, somewhere());
        committing.push_back(microseconds(now() - start).count());
    }
    std::printf("pwrite + fdatasync:    %d times; the thread went to sleep %ld times; median %.0f us in the calls\n",
                samples, sleeps() - before_commit, middle(committing));

    // Way out 1: another thread sleeps, and tells the event loop when it is done.
    // ANCHOR: helper
    const int done = check(eventfd(0, EFD_CLOEXEC), "eventfd");
    event = {.events = EPOLLIN, .data = {.fd = done}};
    check(epoll_ctl(ep, EPOLL_CTL_ADD, done, &event), "epoll_ctl");

    std::thread helper([&] {
        commit(fd, buffer, 0);  // this thread sleeps until the disk is done
        const std::uint64_t one = 1;
        check(write(done, &one, sizeof one), "write");  // wakes the event loop
    });

    check(epoll_wait(ep, &event, 1, -1), "epoll_wait");  // sockets and the helper, in one place
    // ANCHOR_END: helper
    helper.join();
    std::printf("helper thread:         epoll_wait reported %s\n", event.data.fd == done ? "the finished write" : "something else");

    // io_uring: submitting is short, and the answer arrives later in the completion queue.
    io_uring ring;
    if (const int error = io_uring_queue_init(8, &ring, 0); error < 0) die("io_uring_queue_init", -error);
    make_cold(fd);
    std::vector<double> submitting, finishing;
    const long before_uring = sleeps();
    for (int i = 0; i < samples; ++i) {
        const auto start = now();
        io_uring_sqe* sqe = io_uring_get_sqe(&ring);
        io_uring_prep_read(sqe, fd, buffer, block, static_cast<__u64>(somewhere()));
        io_uring_submit(&ring);
        submitting.push_back(microseconds(now() - start).count());
        io_uring_cqe* cqe;
        while (io_uring_peek_cqe(&ring, &cqe) != 0) {}  // free to do other work here; we only look
        if (cqe->res != static_cast<int>(block)) die("read", -cqe->res);
        io_uring_cqe_seen(&ring, cqe);
        finishing.push_back(microseconds(now() - start).count());
    }
    std::printf("io_uring read:         the thread went to sleep %ld times; median %.0f us to submit, %.0f us until the data was there\n",
                sleeps() - before_uring, middle(submitting), middle(finishing));

    // And the write: two linked requests, one syscall.
    submitting.clear(), finishing.clear();
    const long before_uring_commit = sleeps();
    for (int i = 0; i < samples; ++i) {
        const auto where = static_cast<__u64>(somewhere());
        const auto start = now();
        // ANCHOR: uring-commit
        io_uring_sqe* sqe = io_uring_get_sqe(&ring);
        io_uring_prep_write(sqe, fd, buffer, block, where);
        sqe->flags |= IOSQE_IO_LINK;  // the next request starts after this one

        sqe = io_uring_get_sqe(&ring);
        io_uring_prep_fsync(sqe, fd, IORING_FSYNC_DATASYNC);
        io_uring_submit(&ring);  // both of them, in one syscall
        // ANCHOR_END: uring-commit
        submitting.push_back(microseconds(now() - start).count());
        for (int left = 2; left > 0;) {
            io_uring_cqe* cqe;
            if (io_uring_peek_cqe(&ring, &cqe) != 0) continue;  // free to do other work here
            if (cqe->res < 0) die("commit", -cqe->res);
            io_uring_cqe_seen(&ring, cqe);
            --left;
        }
        finishing.push_back(microseconds(now() - start).count());
    }
    std::printf("io_uring write+fsync:  the thread went to sleep %ld times; median %.0f us to submit, %.0f us until the disk had it\n",
                sleeps() - before_uring_commit, middle(submitting), middle(finishing));
    io_uring_queue_exit(&ring);
    unlink(path.c_str());
}

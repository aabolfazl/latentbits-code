// The same echo server three times: a thread per connection, epoll, and io_uring.
// Each run_* takes a listening socket and never returns. bench.cpp runs them; echo.cpp starts one by name.
#pragma once
#include <array>
#include <cstdint>
#include <liburing.h>
#include <memory>
#include <sys/epoll.h>
#include <thread>
#include <unordered_map>

#include "common.hpp"

inline constexpr std::size_t buffer_size = 4096;

// Every byte goes out, also when the kernel takes only a part of it. A client that stops reading gets disconnected
// here; a real epoll server keeps the rest and waits for EPOLLOUT.
inline bool send_all(int fd, const char* data, std::size_t size) {
    while (size > 0) {
        const ssize_t sent = send(fd, data, size, MSG_NOSIGNAL);
        if (sent <= 0) return false;
        data += sent;
        size -= static_cast<std::size_t>(sent);
    }
    return true;
}

// ANCHOR: threads
inline void run_threads(int listen_fd) {
    for (;;) {
        const int fd = check(accept(listen_fd, nullptr, nullptr), "accept");
        no_delay(fd);
        std::thread([fd] {
            char buffer[buffer_size];
            for (;;) {
                const ssize_t n = recv(fd, buffer, sizeof buffer, 0);  // the thread sleeps here
                if (n <= 0 || !send_all(fd, buffer, n)) break;
            }
            close(fd);
        }).detach();
    }
}
// ANCHOR_END: threads

// ANCHOR: epoll
inline void run_epoll(int listen_fd) {
    const int ep = check(epoll_create1(EPOLL_CLOEXEC), "epoll_create1");
    set_nonblocking(listen_fd);

    epoll_event interest{.events = EPOLLIN, .data = {.fd = listen_fd}};
    check(epoll_ctl(ep, EPOLL_CTL_ADD, listen_fd, &interest), "epoll_ctl");

    std::array<epoll_event, 1024> ready;
    char buffer[buffer_size];
    for (;;) {
        const int count = epoll_wait(ep, ready.data(), ready.size(), -1);  // the only place we sleep
        for (int i = 0; i < count; ++i) {
            const int fd = ready[i].data.fd;
            if (fd == listen_fd) {
                const int client = accept4(listen_fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (client < 0) continue;
                no_delay(client);
                interest = {.events = EPOLLIN, .data = {.fd = client}};
                check(epoll_ctl(ep, EPOLL_CTL_ADD, client, &interest), "epoll_ctl");
                continue;
            }
            // epoll only said "ready". Moving the bytes is still our job: one recv, one send.
            const ssize_t n = recv(fd, buffer, sizeof buffer, 0);
            if (n < 0 && errno == EAGAIN) continue;
            if (n <= 0 || !send_all(fd, buffer, n)) close(fd);  // close also removes it from epoll
        }
    }
}
// ANCHOR_END: epoll

// ANCHOR: uring-connection
struct connection {
    int fd;
    bool sending = false;
    std::size_t size = 0, sent = 0;
    std::array<char, buffer_size> buffer{};  // the kernel writes here while we do other work
};
// ANCHOR_END: uring-connection

inline io_uring_sqe* next_sqe(io_uring& ring) {
    io_uring_sqe* sqe = io_uring_get_sqe(&ring);
    if (!sqe) {  // the submission queue is full: hand it over and take a fresh slot
        check(io_uring_submit(&ring), "io_uring_submit");
        sqe = io_uring_get_sqe(&ring);
    }
    return sqe;
}

// ANCHOR: uring-ask
inline void ask_recv(io_uring& ring, connection* c) {
    io_uring_sqe* sqe = next_sqe(ring);  // a free slot in the submission queue
    io_uring_prep_recv(sqe, c->fd, c->buffer.data(), c->buffer.size(), 0);
    io_uring_sqe_set_data(sqe, c);       // comes back with the result
    c->sending = false;
}
// ANCHOR_END: uring-ask

inline void ask_send(io_uring& ring, connection* c) {
    io_uring_sqe* sqe = next_sqe(ring);
    io_uring_prep_send(sqe, c->fd, c->buffer.data() + c->sent, c->size - c->sent, MSG_NOSIGNAL);
    io_uring_sqe_set_data(sqe, c);
    c->sending = true;
}

inline void run_uring(int listen_fd) {
    io_uring ring;
    if (const int error = io_uring_queue_init(4096, &ring, 0); error < 0) die("io_uring_queue_init", -error);

    std::unordered_map<connection*, std::unique_ptr<connection>> connections;
    const auto ask_accept = [&] {
        io_uring_sqe* sqe = next_sqe(ring);
        io_uring_prep_accept(sqe, listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
        io_uring_sqe_set_data(sqe, nullptr);  // no connection yet
    };
    ask_accept();

    // ANCHOR: uring-loop
    for (;;) {
        io_uring_submit_and_wait(&ring, 1);  // everything we asked for, and the sleep, in one syscall

        io_uring_cqe* cqe;
        unsigned head, count = 0;
        io_uring_for_each_cqe(&ring, head, cqe) {
            ++count;
            auto* c = static_cast<connection*>(io_uring_cqe_get_data(cqe));
            const int result = cqe->res;  // what recv, send or accept would have returned
            if (!c) {
                if (result >= 0) {
                    no_delay(result);
                    auto fresh = std::make_unique<connection>(connection{.fd = result});
                    ask_recv(ring, fresh.get());
                    connections.emplace(fresh.get(), std::move(fresh));
                }
                ask_accept();
            } else if (result <= 0) {
                close(c->fd);
                connections.erase(c);
            } else if (!c->sending) {
                c->size = result, c->sent = 0;  // the bytes are already in our buffer
                ask_send(ring, c);
            } else if ((c->sent += result) < c->size) {
                ask_send(ring, c);
            } else {
                ask_recv(ring, c);
            }
        }
        io_uring_cq_advance(&ring, count);
    }
    // ANCHOR_END: uring-loop
}

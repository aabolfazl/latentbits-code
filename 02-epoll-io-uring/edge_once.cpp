// What happens when 8 KB arrive and we read only 1 KB: level-triggered epoll tells us again, edge-triggered does not.
#include <cstdint>
#include <sys/epoll.h>
#include <utility>

#include "common.hpp"

// ANCHOR: once
// 8192 bytes are waiting on fd. Read 1024 of them per wake-up and count the wake-ups.
static void read_once_per_event(const char* name, int fd, std::uint32_t mode) {
    const int ep = check(epoll_create1(0), "epoll_create1");
    epoll_event event{.events = EPOLLIN | mode, .data = {.fd = fd}};
    check(epoll_ctl(ep, EPOLL_CTL_ADD, fd, &event), "epoll_ctl");

    char buffer[1024];
    int wakeups = 0;
    ssize_t total = 0;
    while (epoll_wait(ep, &event, 1, 1000) == 1) {  // give up after one silent second
        ++wakeups;
        const ssize_t n = recv(fd, buffer, sizeof buffer, 0);
        if (n <= 0) break;
        total += n;
    }
    std::printf("%-16s %d wake-ups, %zd of 8192 bytes read\n", name, wakeups, total);
    close(ep);
}
// ANCHOR_END: once

int main() {
    for (const auto& [name, mode] : {std::pair{"level-triggered", 0u}, std::pair{"edge-triggered", std::uint32_t{EPOLLET}}}) {
        int pair[2];
        check(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), "socketpair");
        set_nonblocking(pair[0]);
        char data[8192] = {};
        if (send(pair[1], data, sizeof data, 0) != sizeof data) die("send");
        read_once_per_event(name, pair[0], mode);
        close(pair[0]);
        close(pair[1]);
    }
}

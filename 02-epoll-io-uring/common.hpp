// Small helpers shared by the samples: sockets, pinning, and errors that stop the program.
#pragma once
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sched.h>
#include <sys/socket.h>
#include <unistd.h>

[[noreturn]] inline void die(const char* what, int err = errno) {
    std::fprintf(stderr, "%s: %s\n", what, std::strerror(err));
    std::exit(1);
}

inline int check(int result, const char* what) {
    if (result < 0) die(what);
    return result;
}

inline sockaddr_in local_address(unsigned short port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    return address;
}

// Port 0 lets the kernel pick a free one; port_of() tells which.
inline int listen_on(unsigned short port) {
    const int fd = check(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), "socket");
    const int on = 1;
    check(setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on), "SO_REUSEADDR");
    const auto address = local_address(port);
    check(bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address), "bind");
    check(listen(fd, SOMAXCONN), "listen");
    return fd;
}

inline unsigned short port_of(int fd) {
    sockaddr_in address{};
    socklen_t length = sizeof address;
    check(getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length), "getsockname");
    return ntohs(address.sin_port);
}

inline int connect_to(unsigned short port) {
    const int fd = check(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), "socket");
    const auto address = local_address(port);
    check(connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address), "connect");
    const int on = 1;
    check(setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on), "TCP_NODELAY");
    return fd;
}

inline void set_nonblocking(int fd) {
    const int flags = check(fcntl(fd, F_GETFL), "F_GETFL");
    check(fcntl(fd, F_SETFL, flags | O_NONBLOCK), "O_NONBLOCK");
}

inline void no_delay(int fd) {
    const int on = 1;
    check(setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on), "TCP_NODELAY");
}

// Threads started afterwards inherit the pinning, so a whole server stays on one core.
inline void pin_to_core(int core) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    check(sched_setaffinity(0, sizeof set, &set), "sched_setaffinity");
}

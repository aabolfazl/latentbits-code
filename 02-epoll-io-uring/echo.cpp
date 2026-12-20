// Starts one of the echo servers: ./echo threads|epoll|uring [port]. Try it with: nc 127.0.0.1 9000
#include <string_view>

#include "servers.hpp"

int main(int argc, char** argv) {
    const std::string_view kind = argc > 1 ? argv[1] : "";
    const int fd = listen_on(static_cast<unsigned short>(argc > 2 ? std::atoi(argv[2]) : 9000));
    if (kind == "threads") run_threads(fd);
    if (kind == "epoll") run_epoll(fd);
    if (kind == "uring") run_uring(fd);
    std::fprintf(stderr, "usage: %s threads|epoll|uring [port]\n", argv[0]);
    return 2;
}

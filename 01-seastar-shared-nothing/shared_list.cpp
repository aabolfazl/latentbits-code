// Snippet 1 of the post: a classic thread pool with one shared connection list.
#include <mutex>
#include <thread>
#include <vector>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

void handle(int fd) { close(fd); }   // stub for the test

int make_listen_socket(unsigned short port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    listen(fd, 128);
    return fd;
}

// ---- post snippet starts ----
std::mutex mtx;
std::vector<int> connections;            // shared between all threads

void worker(int listen_fd) {
    for (;;) {
        int fd = accept(listen_fd, nullptr, nullptr);
        {
            std::lock_guard lock(mtx);   // everyone waits here
            connections.push_back(fd);
        }
        handle(fd);                      // blocking read and write
    }
}

int main() {
    int listen_fd = make_listen_socket(8080);
    std::vector<std::thread> pool;
    for (int i = 0; i < 16; ++i)
        pool.emplace_back(worker, listen_fd);
    for (auto& t : pool) t.join();
}
// ---- post snippet ends ----

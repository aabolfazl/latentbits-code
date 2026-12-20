// Ping-pong benchmark for the three echo servers. The server process is pinned to one core; the clients run on four
// others. Every connection sends 64 bytes, waits for them to come back, and sends again. For the server only, the
// kernel counts syscalls (tracepoint raw_syscalls:sys_enter), context switches and CPU time while the clients run.
// Usage: ./bench [repeats]   (root, with tracefs mounted on /sys/kernel/tracing; run.sh does both)
#include <algorithm>
#include <chrono>
#include <csignal>
#include <fstream>
#include <linux/perf_event.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <vector>

#include "servers.hpp"

static constexpr int server_core = 1, client_cores[] = {2, 3, 4, 5}, clients = 4;
static constexpr std::size_t message = 64;

static int counter(pid_t pid, std::uint32_t type, std::uint64_t config) {
    perf_event_attr attr{};
    attr.size = sizeof attr;
    attr.type = type;
    attr.config = config;
    attr.inherit = 1;  // also the threads the server starts later
    return check(static_cast<int>(syscall(SYS_perf_event_open, &attr, pid, -1, -1, 0)), "perf_event_open");
}

static std::uint64_t value(int fd) {
    std::uint64_t count = 0;
    if (read(fd, &count, sizeof count) != sizeof count) die("read counter");
    return count;
}

// One client thread: drives its connections until each has done `rounds` round trips.
static void ping(const std::vector<int>& sockets, long rounds) {
    const int ep = check(epoll_create1(0), "epoll_create1");
    std::unordered_map<int, long> left;
    std::unordered_map<int, std::size_t> got;
    char out[message] = {}, in[message];
    for (const int fd : sockets) {
        epoll_event event{.events = EPOLLIN, .data = {.fd = fd}};
        check(epoll_ctl(ep, EPOLL_CTL_ADD, fd, &event), "epoll_ctl");
        left[fd] = rounds;
        if (send(fd, out, message, 0) != message) die("client send");
    }
    std::size_t open = sockets.size();
    std::array<epoll_event, 512> ready;
    while (open > 0) {
        const int count = epoll_wait(ep, ready.data(), ready.size(), 10000);
        if (count <= 0) die("clients got no answer for 10 s");
        for (int i = 0; i < count; ++i) {
            const int fd = ready[i].data.fd;
            const ssize_t n = recv(fd, in, message - got[fd], 0);
            if (n <= 0) die("client recv");
            if ((got[fd] += n) < message) continue;
            got[fd] = 0;
            if (--left[fd] == 0) {check(epoll_ctl(ep, EPOLL_CTL_DEL, fd, nullptr), "epoll_ctl"); --open; continue;}
            if (send(fd, out, message, 0) != message) die("client send");
        }
    }
    close(ep);
}

struct sample {double rate, cpu, syscalls, switches;};

static void everyone(const std::vector<int> (&groups)[clients], long rounds) {
    std::vector<std::thread> threads;
    for (int i = 0; i < clients; ++i)
        if (!groups[i].empty()) threads.emplace_back([&, i] {pin_to_core(client_cores[i]); ping(groups[i], rounds);});
    for (auto& thread : threads) thread.join();
}

static sample measure(void (*server)(int), int connections, long messages, std::uint64_t tracepoint) {
    const int listen_fd = listen_on(0);
    const unsigned short port = port_of(listen_fd);
    int go[2];
    check(pipe(go), "pipe");
    const pid_t pid = check(fork(), "fork");
    if (pid == 0) {
        char byte;
        if (read(go[0], &byte, 1) != 1) _exit(1);  // wait until the parent has attached its counters
        pin_to_core(server_core);
        server(listen_fd);
        _exit(0);
    }
    const int syscalls = counter(pid, PERF_TYPE_TRACEPOINT, tracepoint);
    const int switches = counter(pid, PERF_TYPE_SOFTWARE, PERF_COUNT_SW_CONTEXT_SWITCHES);
    const int cpu = counter(pid, PERF_TYPE_SOFTWARE, PERF_COUNT_SW_TASK_CLOCK);  // nanoseconds on the core
    if (write(go[1], "", 1) != 1) die("write");

    std::vector<int> groups[clients];
    for (int i = 0; i < connections; ++i) groups[i % clients].push_back(connect_to(port));
    const long rounds = std::max(1L, messages / connections);
    everyone(groups, std::max(1L, rounds / 10));  // warm up: accepts, buffers, caches

    const auto calls_before = value(syscalls), switches_before = value(switches), cpu_before = value(cpu);
    const auto start = std::chrono::steady_clock::now();
    everyone(groups, rounds);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const double total = static_cast<double>(rounds) * connections;
    const sample result{total / seconds, (value(cpu) - cpu_before) / total, (value(syscalls) - calls_before) / total, (value(switches) - switches_before) / total};

    check(kill(pid, SIGKILL), "kill");
    check(waitpid(pid, nullptr, 0), "waitpid");
    for (const auto& group : groups) for (const int fd : group) close(fd);
    for (const int fd : {listen_fd, go[0], go[1], syscalls, switches, cpu}) close(fd);
    return result;
}

int main(int argc, char** argv) {
    const int repeats = argc > 1 ? std::atoi(argv[1]) : 5;
    std::uint64_t tracepoint = 0;
    if (!(std::ifstream("/sys/kernel/tracing/events/raw_syscalls/sys_enter/id") >> tracepoint)) die("tracepoint id (is tracefs mounted?)", ENOENT);
    const rlimit files{8192, 8192};
    check(setrlimit(RLIMIT_NOFILE, &files), "setrlimit");

    struct {const char* name; void (*run)(int);} servers[] = {{"threads", run_threads}, {"epoll", run_epoll}, {"io_uring", run_uring}};
    std::printf("%-10s %11s %22s %22s %22s %22s\n", "server", "connections", "thousand messages/s", "server CPU us/message", "syscalls/message", "switches/message");
    for (const int connections : {1, 64, 1000}) {
        // Servers take turns inside each repeat, so a slow moment of the machine does not hit only one of them.
        std::vector<sample> samples[3];
        for (int repeat = 0; repeat < repeats; ++repeat)
            for (int s = 0; s < 3; ++s) samples[s].push_back(measure(servers[s].run, connections, connections == 1 ? 60000 : 400000, tracepoint));
        for (int s = 0; s < 3; ++s) {
            const auto summary = [&](auto field, double scale, int digits) {
                std::vector<double> values;
                for (const auto& one : samples[s]) values.push_back(field(one) * scale);
                std::ranges::sort(values);
                char text[64];
                std::snprintf(text, sizeof text, "%.*f (%.*f-%.*f)", digits, values[values.size() / 2], digits, values.front(), digits, values.back());
                return std::string(text);
            };
            std::printf("%-10s %11d %22s %22s %22s %22s\n", servers[s].name, connections,
                        summary([](const sample& x) {return x.rate;}, 1e-3, 0).c_str(),
                        summary([](const sample& x) {return x.cpu;}, 1e-3, 2).c_str(),
                        summary([](const sample& x) {return x.syscalls;}, 1, 3).c_str(),
                        summary([](const sample& x) {return x.switches;}, 1, 3).c_str());
            std::fflush(stdout);
        }
    }
}

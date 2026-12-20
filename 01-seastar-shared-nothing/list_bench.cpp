// Measures only the "add a connection to a list" part of the two servers in the post.
// Every thread adds OPS integers (stand-ins for file descriptors) to a list.
//   shared     : one vector for all threads, behind one std::mutex          (the thread-pool server)
//   own+lock   : one vector per thread, each with its own mutex, never contended
//   own        : one vector per thread, no lock, 64 bytes apart            (the per-core server)
//   own-packed : one vector per thread, no lock, but the vector headers sit next to each other,
//                so several threads write to the same cache line (false sharing)
// No accept(), no I/O: this is the cost of sharing, nothing else.
//
// On Linux it also reads perf counters for every thread: context switches, CPU migrations and
// CPU time always; cycles, instructions, cache misses and L1D read misses when the machine has a
// PMU (a VM often has none, then those columns say n/a).
//
// Usage: list_bench [max_threads] [mode|all] [only_threads] [repeats]
#include <pthread.h>
#include <sched.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifdef __linux__
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

constexpr int OPS = 2'000'000;

void pin_to_core(unsigned core) {
#ifdef __linux__
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
#else
    (void)core;   // macOS has no way to pin a thread to a core
#endif
}

// ---- perf counters (Linux only)
enum ev { CYCLES, INSTRUCTIONS, CACHE_MISSES, L1D_MISSES, CTX_SWITCHES, MIGRATIONS, TASK_CLOCK, N_EV };

struct thread_counters {
    int fd[N_EV];
    int64_t value[N_EV];

    void open() {
        for (int e = 0; e < N_EV; ++e) { fd[e] = -1; value[e] = -1; }
#ifdef __linux__
        const struct { uint32_t type; uint64_t config; } spec[N_EV] = {
            {PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES},
            {PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS},
            {PERF_TYPE_HARDWARE, PERF_COUNT_HW_CACHE_MISSES},
            {PERF_TYPE_HW_CACHE, PERF_COUNT_HW_CACHE_L1D | (PERF_COUNT_HW_CACHE_OP_READ << 8) |
                                 (PERF_COUNT_HW_CACHE_RESULT_MISS << 16)},
            {PERF_TYPE_SOFTWARE, PERF_COUNT_SW_CONTEXT_SWITCHES},
            {PERF_TYPE_SOFTWARE, PERF_COUNT_SW_CPU_MIGRATIONS},
            {PERF_TYPE_SOFTWARE, PERF_COUNT_SW_TASK_CLOCK},
        };
        for (int e = 0; e < N_EV; ++e) {
            perf_event_attr a{};
            a.size = sizeof(a);
            a.type = spec[e].type;
            a.config = spec[e].config;
            a.disabled = 1;
            a.exclude_hv = 1;
            fd[e] = syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);    // this thread, any CPU
            if (fd[e] < 0) {                                              // retry user space only
                a.exclude_kernel = 1;
                fd[e] = syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);
            }
        }
#endif
    }
    void start() {
#ifdef __linux__
        for (int e = 0; e < N_EV; ++e)
            if (fd[e] >= 0) { ioctl(fd[e], PERF_EVENT_IOC_RESET, 0); ioctl(fd[e], PERF_EVENT_IOC_ENABLE, 0); }
#endif
    }
    void stop() {
#ifdef __linux__
        for (int e = 0; e < N_EV; ++e) {
            if (fd[e] < 0) continue;
            ioctl(fd[e], PERF_EVENT_IOC_DISABLE, 0);
            uint64_t v = 0;
            if (read(fd[e], &v, sizeof(v)) == sizeof(v)) value[e] = int64_t(v);
            close(fd[e]);
        }
#endif
    }
};

// ---- the lists
struct alignas(64) own_list {        // one cache line apart, so threads don't share a line
    std::mutex mtx;
    std::vector<int> items;
};

enum class mode { shared, own_locked, own, own_packed, count };
const char* mode_name[] = {"shared", "own+lock", "own", "own-packed"};

struct result {
    double mops;
    int64_t total[N_EV];    // summed over threads, -1 if not available
    double wall_sec;
};

result run_once(mode m, unsigned threads) {
    std::mutex shared_mtx;
    std::vector<int> shared_items;
    std::vector<own_list> own(threads);
    std::vector<std::vector<int>> packed(threads);      // headers 24 bytes apart: shared cache lines
    // Allocate and touch all memory before the clock starts, so page faults are not measured.
    if (m == mode::shared) { shared_items.resize(size_t(OPS) * threads); shared_items.clear(); }
    else if (m == mode::own_packed) for (auto& p : packed) { p.resize(OPS); p.clear(); }
    else for (auto& o : own) { o.items.resize(OPS); o.items.clear(); }

    std::vector<thread_counters> ctr(threads);
    std::atomic<unsigned> ready{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t) {
        pool.emplace_back([&, t] {
            pin_to_core(t);
            ctr[t].open();
            ready++;
            while (!go.load(std::memory_order_acquire)) {}
            ctr[t].start();
            for (int i = 0; i < OPS; ++i) {
                switch (m) {
                case mode::shared: {
                    std::lock_guard lock(shared_mtx);
                    shared_items.push_back(i);
                    break;
                }
                case mode::own_locked: {
                    std::lock_guard lock(own[t].mtx);
                    own[t].items.push_back(i);
                    break;
                }
                case mode::own:
                    own[t].items.push_back(i);
                    break;
                case mode::own_packed:
                    packed[t].push_back(i);
                    break;
                default:
                    break;
                }
            }
            ctr[t].stop();
        });
    }
    while (ready.load() != threads) {}
    auto start = std::chrono::steady_clock::now();
    go.store(true, std::memory_order_release);
    for (auto& th : pool) th.join();
    double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    size_t total = m == mode::shared ? shared_items.size() : 0;
    for (auto& o : own) total += o.items.size();
    for (auto& p : packed) total += p.size();
    if (total != size_t(OPS) * threads) { std::fprintf(stderr, "lost items\n"); std::exit(1); }

    result r{double(total) / sec / 1e6, {}, sec};   // million adds per second, all threads together
    for (int e = 0; e < N_EV; ++e) {
        r.total[e] = 0;
        for (auto& c : ctr) {
            if (c.value[e] < 0) { r.total[e] = -1; break; }
            r.total[e] += c.value[e];
        }
    }
    return r;
}

static std::string per_kilo_adds(int64_t v, double adds) {
    if (v < 0) return "n/a";
    char b[32];
    std::snprintf(b, sizeof(b), "%.2f", double(v) / adds * 1000.0);
    return b;
}

int main(int argc, char** argv) {
    unsigned max_threads = argc > 1 ? std::stoul(argv[1]) : std::thread::hardware_concurrency();
    std::string only_mode = argc > 2 ? argv[2] : "all";
    unsigned only_threads = argc > 3 ? std::stoul(argv[3]) : 0;
    int repeats = argc > 4 ? std::stoi(argv[4]) : 5;

    std::printf("threads,mode");
    for (int k = 0; k < repeats; ++k) std::printf(",run%d", k + 1);
    std::printf(",median_mops,ctx_switches,migrations,cpu_busy_pct,"
                "cycles_per_1k_adds,instructions_per_1k_adds,cache_misses_per_1k_adds,l1d_misses_per_1k_adds\n");
    for (unsigned threads = 1; threads <= max_threads; threads *= 2) {
        if (only_threads && threads != only_threads) continue;
        for (int mi = 0; mi < int(mode::count); ++mi) {
            if (only_mode != "all" && only_mode != mode_name[mi]) continue;
            std::vector<result> rs;
            for (int k = 0; k < repeats; ++k) rs.push_back(run_once(mode(mi), threads));
            std::printf("%u,%s", threads, mode_name[mi]);
            for (auto& r : rs) std::printf(",%.1f", r.mops);
            std::sort(rs.begin(), rs.end(), [](const result& a, const result& b) { return a.mops < b.mops; });
            const result& med = rs[rs.size() / 2];   // counters below come from the median run
            double adds = double(OPS) * threads;
            std::string busy = "n/a";
            if (med.total[TASK_CLOCK] >= 0) {
                char b[32];
                std::snprintf(b, sizeof(b), "%.0f", double(med.total[TASK_CLOCK]) / (med.wall_sec * 1e9 * threads) * 100.0);
                busy = b;
            }
            std::printf(",%.1f,%s,%s,%s,%s,%s,%s,%s\n", med.mops,
                        med.total[CTX_SWITCHES] < 0 ? "n/a" : std::to_string(med.total[CTX_SWITCHES]).c_str(),
                        med.total[MIGRATIONS] < 0 ? "n/a" : std::to_string(med.total[MIGRATIONS]).c_str(),
                        busy.c_str(),
                        per_kilo_adds(med.total[CYCLES], adds).c_str(),
                        per_kilo_adds(med.total[INSTRUCTIONS], adds).c_str(),
                        per_kilo_adds(med.total[CACHE_MISSES], adds).c_str(),
                        per_kilo_adds(med.total[L1D_MISSES], adds).c_str());
            std::fflush(stdout);
        }
    }
}

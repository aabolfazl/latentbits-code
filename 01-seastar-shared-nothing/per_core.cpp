// Snippet 2 of the post: one pinned io_context per core, SO_REUSEPORT on every acceptor.
// The test harness at the bottom opens connections and prints how many each shard got.
#include <boost/asio.hpp>
#include <pthread.h>
#include <sched.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

using boost::asio::ip::tcp;

// ---- post snippet starts ----
using reuse_port = boost::asio::detail::socket_option::boolean<SOL_SOCKET, SO_REUSEPORT>;

void pin_to_core(unsigned core) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

struct shard {
    boost::asio::io_context io;          // this core's event loop
    tcp::acceptor acceptor{io};
    std::vector<tcp::socket> conns;      // only this thread touches it, no lock

    void accept_next() {
        acceptor.async_accept([this](boost::system::error_code ec, tcp::socket s) {
            if (!ec) conns.push_back(std::move(s));
            accept_next();
        });
    }

    void run(unsigned core, unsigned short port) {
        pin_to_core(core);
        tcp::endpoint ep(tcp::v4(), port);
        acceptor.open(ep.protocol());
        acceptor.set_option(reuse_port(true));   // every shard binds the same port
        acceptor.bind(ep);
        acceptor.listen();
        accept_next();
        io.run();
    }
};
// ---- post snippet ends ----

int main(int argc, char** argv) {
    unsigned n = argc > 1 ? std::stoul(argv[1]) : std::thread::hardware_concurrency();
    int clients = argc > 2 ? std::stoi(argv[2]) : 1000;
    std::vector<std::unique_ptr<shard>> shards;
    std::vector<std::thread> threads;
    std::atomic<unsigned> ready{0};
    for (unsigned c = 0; c < n; ++c) {
        shards.push_back(std::make_unique<shard>());
        threads.emplace_back([&s = *shards.back(), c] { s.run(c, 8080); });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // Test only: open connections from one client thread, each from a new source port.
    boost::asio::io_context cio;
    std::vector<tcp::socket> keep;
    for (int i = 0; i < clients; ++i) {
        tcp::socket s(cio);
        s.connect(tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 8080));
        keep.push_back(std::move(s));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    for (auto& s : shards) boost::asio::post(s->io, [&s] { s->io.stop(); });
    for (auto& t : threads) t.join();

    unsigned total = 0;
    for (unsigned c = 0; c < n; ++c) {
        std::printf("shard %u (core %u): %zu connections\n", c, c, shards[c]->conns.size());
        total += shards[c]->conns.size();
    }
    std::printf("total %u of %d\n", total, clients);
}

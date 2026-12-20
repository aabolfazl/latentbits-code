# epoll and io_uring: how one thread never waits

The code behind the post. One echo server written three times, and two small experiments.

| File | What it shows |
|---|---|
| `servers.hpp` | The echo server with a thread per connection, with epoll, and with io_uring |
| `echo.cpp` | Runs one of them: `./echo threads\|epoll\|uring [port]`, then `nc 127.0.0.1 9000` |
| `edge_once.cpp` | Reading once per event: fine with level-triggered epoll, stuck with edge-triggered |
| `files.cpp` | Regular files: epoll refuses them, `O_NONBLOCK` does nothing; a write handed to a helper thread, and the same write through io_uring |
| `bench.cpp` | Throughput, CPU time, syscalls and context switches per message for the three servers |
| `results.txt` | Output of `./run.sh 7`, the source of the post's charts. Its part on files was run again into `results-files.txt` |
| `results-files.txt` | Output of `./run.sh files` |
| `figures/` | The post's figures, each a self-contained HTML page |

Run everything with Docker, from this directory:

```bash
./run.sh 7
```

The container runs with `--privileged`: the benchmark reads kernel counters, and Docker's default seccomp profile
blocks io_uring (the script shows that first). It is removed when the run ends. On a Linux machine with liburing:

```bash
g++ -std=c++20 -O2 -pthread echo.cpp -o echo -luring
```

Regions marked `ANCHOR: name` and `ANCHOR_END: name` are the parts the post shows.

The servers are written to be read. They leave out what a real one needs, such as keeping unsent bytes until
`EPOLLOUT`, timeouts, and a limit on connections.

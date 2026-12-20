# The beating heart of ScyllaDB, part 1: Seastar and shared nothing

The code behind [the post](https://latentbits.dev/writing/seastar-shared-nothing/).

| File | What it is |
|---|---|
| `shared_list.cpp` | The first sample: a thread pool with one connection list behind a mutex |
| `per_core.cpp` | The second sample: one pinned `io_context` per core, every acceptor on the same port with `SO_REUSEPORT`. A test at the bottom counts the connections each shard gets |
| `list_bench.cpp` | Measures only adding to a list: one shared list behind a mutex against one list per thread |
| `run.sh` | Builds the three in an `ubuntu:24.04` container and runs the tests |
| `results.txt` | The output the post's numbers come from, run on 2026-11-20 |

```bash
./run.sh
```

The container runs with `--privileged`, so `list_bench` can read the kernel's context switch counters.

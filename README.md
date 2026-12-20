# Code from Latent Bits

The code behind the posts on [latentbits.dev](https://latentbits.dev), one folder per post. Every sample here was
compiled and run for the post, and each folder says how to run it again.

| Folder | Post |
|---|---|
| [`01-seastar-shared-nothing`](01-seastar-shared-nothing) | [The beating heart of ScyllaDB, part 1: Seastar and shared nothing](https://latentbits.dev/writing/seastar-shared-nothing/) |
| [`02-epoll-io-uring`](02-epoll-io-uring) | epoll and io_uring: how one thread never waits |

The samples are Linux programs. The `run.sh` in each folder builds and runs them in a Docker container, so a Mac with
Docker Desktop is enough.

The code is written to be read next to the post. It leaves out what production code needs, such as timeouts and limits.

#!/usr/bin/env bash
# Builds the samples in a Linux container and runs them, from this directory.
# Usage: ./run.sh [repeats]   or   ./run.sh build   to only check that everything compiles
#        ./run.sh files       to run only the file experiments
set -euo pipefail
IMAGE=latentbits-epoll-uring
docker build -q -t "$IMAGE" - <<'DOCKER' >/dev/null
FROM ubuntu:24.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq g++ liburing-dev >/dev/null
DOCKER

# All four at once, and before anything is measured. xargs fails if one of them does not compile.
BUILD='mkdir -p /out; printf "%s\n" echo edge_once files bench | xargs -P 4 -I{} g++ -std=c++20 -O2 -Wall -Wextra -pthread {}.cpp -o /out/{} -luring'
if [ "${1:-}" = build ]; then exec docker run --rm -v "$PWD":/src:ro -w /src "$IMAGE" bash -ec "$BUILD"; fi
if [ "${1:-}" = files ]; then
    exec docker run --rm --privileged -v "$PWD":/src:ro -v /data -w /src "$IMAGE" bash -ec "$BUILD; uname -sr; /out/files /data"
fi

echo "== io_uring with Docker's default seccomp profile"
docker run --rm -v "$PWD":/src:ro -w /src "$IMAGE" bash -c "mkdir /out && g++ -std=c++20 -O2 echo.cpp -o /out/echo -luring && (timeout 2 /out/echo uring 9000; echo exit \$?)"

# --privileged: perf counters, tracefs, and io_uring, which the default profile blocks.
# The anonymous volume is on the VM's disk filesystem, not on the container's overlay.
docker run --rm --privileged -v "$PWD":/src:ro -v /data -w /src "$IMAGE" bash -ec "
$BUILD
mount -t tracefs tracefs /sys/kernel/tracing 2>/dev/null || true
echo '== machine'; uname -sr; nproc; g++ --version | head -1; dpkg-query -W -f 'liburing \${Version}\n' liburing-dev; stat -f -c 'disk filesystem %T' /data
echo '== edge_once'; /out/edge_once
echo '== files'; /out/files /data
echo '== bench'; /out/bench ${1:-5}
"

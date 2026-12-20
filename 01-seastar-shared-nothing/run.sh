#!/usr/bin/env bash
# Compile both post samples and run the SO_REUSEPORT test in a Linux container.
# Usage: ./run.sh   (from this directory)
set -euo pipefail
# --privileged lets list_bench open perf counters inside the container.
docker run --rm --privileged -v "$PWD":/lab -w /lab ubuntu:24.04 bash -c '
set -e
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq >/dev/null && apt-get install -y -qq g++ libboost-dev >/dev/null 2>&1
g++ --version | head -1
uname -r
g++ -std=c++20 -O2 -Wall -Wextra -pthread shared_list.cpp -o /tmp/shared_list && echo "shared_list: compiled"
g++ -std=c++20 -O2 -Wall -Wextra -pthread per_core.cpp -o /tmp/per_core && echo "per_core: compiled"
/tmp/per_core 4 1000
echo ---
/tmp/per_core 4 1000
g++ -std=c++20 -O2 -Wall -Wextra -pthread list_bench.cpp -o /tmp/list_bench && echo "list_bench: compiled"
/tmp/list_bench 8
'

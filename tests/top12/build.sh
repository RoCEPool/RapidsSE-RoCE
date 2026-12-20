#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
test "$(uname -s)" = Linux
uname -a
lscpu
free -h
df -h . /dev/shm
lsblk -d -o NAME,MODEL,SIZE,ROTA
systemd-detect-virt || true
g++ --version
java -version
git status --short --branch
git rev-parse HEAD
for f in /sys/class/thermal/thermal_zone*/temp /sys/devices/system/cpu/cpu*/thermal_throttle/*_throttle_count; do
  if [[ -r $f ]]; then echo "$f $(cat "$f")"; fi
done
if command -v perf >/dev/null; then
  perf stat -e cycles,instructions,branches,branch-misses,cache-misses true || true
fi
python3 -c 'import duckdb;print(duckdb.__version__)'
make -C dbgen dbgen
make -C src -j"${JOBS:-$(nproc)}" release "LINUX_WARNINGS=-Wfatal-errors -Wno-attributes" "LINUX_ERRORS=-Werror=div-by-zero"
exe=$(mktemp)
trap 'rm -f "$exe"' EXIT
g++ -O3 -std=c++17 tests/top12/check.cpp -o "$exe"
SE_TOP2=1 SE_SIMD=0 "$exe"
SE_TOP2=1 SE_SIMD=1 "$exe"

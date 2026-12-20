#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
sf=${1:?scale}
data=${2:?dedicated data directory}
out=${3:?new output directory}
case "$sf" in 1|5|10|30|100) ;; *) exit 2;; esac
[[ "$(systemd-detect-virt || :)" == none ]] || { echo "Native Linux required"; exit 1; }
gb=$((sf*3))
((gb>=6)) || gb=6
(( $(awk '/MemAvailable/ {print $2}' /proc/meminfo) > (gb*5/4+3)*1048576 ))
(( $(df -BK --output=avail /dev/shm|tail -1|tr -d K) > gb*1048576 ))
mkdir -p "$data"
data=$(realpath "$data")
if [[ -z "$(ls -A "$data")" ]]; then
  (( $(df -BK --output=avail "$data"|tail -1|tr -d K) > (sf*2+8)*1048576 ))
  DSS_CONFIG="$PWD/dbgen" DSS_PATH="$data" dbgen/dbgen -s "$sf"
fi
for t in region nation part partsupp supplier customer orders lineitem; do test -s "$data/$t.tbl"; done
exec python3 tests/top12/run.py "$sf" "$data" "$out" --rounds 5 --gb "$gb" --threads "${THREADS:-$(lscpu -p=CORE,SOCKET | grep -v '^#'|sort -u|wc -l)}"

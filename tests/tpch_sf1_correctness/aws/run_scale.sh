#!/bin/bash
# TPC-H at any scale factor on one machine: RapidsSE against DuckDB, unattended.
#
# Used on the AWS instance of the SF100 run and, at a small scale, by the dry-run workflow.
# Every step appends a line to $WORK/status.txt and resource samples go to $WORK/res.log, so
# an observer polling those files sees how far the run got even if the machine stops midway.
#
# Environment (all optional):
#   SF          scale factor                         (default 100)
#   WORK        work directory                       (default /data/tpch)
#   REPO_DIR    an existing checkout; when unset the repository is cloned into $WORK/repo
#   REPO_URL    repository to clone                  (default the public RapidsSE-RoCE)
#   REPO_REF    branch or commit to build            (default main)
#   PARTS       RapidsSE partitions of the node      (default nproc / 2)
#   THREADS     RapidsSE threads                     (default nproc)
#   SE_SIZE     RapidsSE memory size                 (default 75% of RAM, in GB)
#   QTIMEOUT    per-query timeout in seconds         (default 3600)
set -uo pipefail

SF=${SF:-100}
WORK=${WORK:-/data/tpch}
REPO_URL=${REPO_URL:-https://github.com/RoCEPool/RapidsSE-RoCE.git}
REPO_REF=${REPO_REF:-main}
NCPU=$(nproc)
MEM_GB=$(awk '/MemTotal/ {printf "%d", $2/1048576}' /proc/meminfo)
PARTS=${PARTS:-$(( NCPU / 2 > 1 ? NCPU / 2 : 1 ))}
THREADS=${THREADS:-$NCPU}
SE_SIZE=${SE_SIZE:-$(( MEM_GB * 3 / 4 ))GB}
QTIMEOUT=${QTIMEOUT:-3600}
DATA=$WORK/sf$SF
SUDO=; [ "$(id -u)" = 0 ] || SUDO=sudo

mkdir -p "$WORK"
STATUS=$WORK/status.txt
PHASE=start
status() { echo "$(date -u +%H:%M:%S) [$PHASE] $*" | tee -a "$STATUS"; }
phase() { PHASE=$1; shift; status "begin $*"; PHASE_T0=$(date +%s); }
done_() { status "done in $(( $(date +%s) - PHASE_T0 )) s $*"; }
fail() { status "FAILED: $*"; echo FAILED > "$WORK/result"; exit 1; }

# resource samples every 30 s: used memory, /dev/shm use, load average, disk use of $WORK
( while true; do
    echo "$(date -u +%H:%M:%S) mem_used_gb=$(free -g | awk '/Mem:/ {print $3}') shm_used=$(df -h /dev/shm | awk 'NR==2 {print $3}')" \
         "load=$(cut -d' ' -f1 /proc/loadavg) disk_used=$(df -h "$WORK" | awk 'NR==2 {print $3}')" >> "$WORK/res.log"
    sleep 30
  done ) &
SAMPLER=$!
trap 'kill $SAMPLER 2>/dev/null' EXIT

phase survey "machine survey"
status "cpus=$NCPU mem_gb=$MEM_GB model=$(lscpu | sed -n 's/^Model name: *//p' | head -1)"
status "kernel=$(uname -r) os=$(. /etc/os-release; echo "$PRETTY_NAME")"
status "work_disk=$(df -h "$WORK" | awk 'NR==2 {print $2" total, "$4" free"}') shm=$(df -h /dev/shm | awk 'NR==2 {print $2}')"
status "sf=$SF parts=$PARTS threads=$THREADS se_size=$SE_SIZE qtimeout=$QTIMEOUT"
# RapidsSE keeps its data in /dev/shm: make it big enough for SE_SIZE (best effort; a container may refuse)
$SUDO mount -o remount,size=$(( MEM_GB * 9 / 10 ))G /dev/shm 2>/dev/null && status "shm now $(df -h /dev/shm | awk 'NR==2 {print $2}')"
done_

phase deps "packages"
export DEBIAN_FRONTEND=noninteractive
$SUDO apt-get update -qq >> "$WORK/deps.log" 2>&1
$SUDO apt-get install -y -qq build-essential cmake git git-lfs pkg-config autoconf automake libtool bison flex \
    libssl-dev zlib1g-dev uuid-dev openjdk-17-jre-headless python3 python3-pip curl util-linux \
    bc unzip tar gzip xz-utils clang cpio file wget patch rsync perl m4 gawk procps python3-dev binutils \
    >> "$WORK/deps.log" 2>&1 || fail "apt-get install (see deps.log)"
pip3 install --break-system-packages -q duckdb >> "$WORK/deps.log" 2>&1 || fail "pip install duckdb"
done_ "duckdb $(python3 -c 'import duckdb; print(duckdb.__version__)')"

phase source "checkout"
if [ -z "${REPO_DIR:-}" ]; then
  REPO_DIR=$WORK/repo
  export GIT_LFS_SKIP_SMUDGE=1
  [ -d "$REPO_DIR/.git" ] || git clone -q "$REPO_URL" "$REPO_DIR" || fail "git clone"
  git -C "$REPO_DIR" checkout -q "$REPO_REF" || fail "git checkout $REPO_REF"
fi
git config --global --add safe.directory "$REPO_DIR"
git -C "$REPO_DIR" lfs install --local >/dev/null 2>&1
git -C "$REPO_DIR" lfs pull --include="shell/**,thirdparty/**" || fail "git lfs pull"
done_ "commit $(git -C "$REPO_DIR" rev-parse --short=10 HEAD)"

phase build "RapidsSE, -O2, $NCPU jobs"
( cd "$REPO_DIR/src" && make -j "$NCPU" \
    CMAKE_ARGS="-DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ -DANTLR_BUILD_CPP_TESTS=OFF" \
    CPPFLAGS="-std=c++17 -w -O2 -D__LINUX__" CFLAGS="-w -O2" ) > "$WORK/build.log" 2>&1 \
  || { grep -n -B3 -A3 -E '\*\*\*|error:|fatal error|No rule|command not found|CMake Error' "$WORK/build.log" | tail -40 >> "$STATUS"; fail "build (see build.log)"; }
[ -x "$REPO_DIR/bin/rapidsse" ] || fail "bin/rapidsse missing after the build"
done_

phase dbgen "SF$SF in $NCPU chunks"
make -s -C "$REPO_DIR/dbgen" dbgen > "$WORK/dbgen.log" 2>&1 || fail "dbgen build"
mkdir -p "$DATA/chunks"
if [ ! -f "$DATA/lineitem.tbl" ]; then
  # chunked generation is byte-identical to one run once the chunks are joined in order
  PIDS=()
  for i in $(seq 1 "$NCPU"); do
    ( cd "$REPO_DIR/dbgen" && DSS_PATH="$DATA/chunks" DSS_CONFIG="$REPO_DIR/dbgen" ./dbgen -s "$SF" -f -q -C "$NCPU" -S "$i" ) &
    PIDS+=($!)
  done
  # wait for the generators only: a bare wait would also wait for the resource sampler, forever
  for p in "${PIDS[@]}"; do wait "$p" || fail "dbgen chunk (pid $p)"; done
  for t in customer lineitem orders part partsupp supplier; do
    cat $(ls "$DATA/chunks/$t.tbl."* | sort -t. -k3 -n) > "$DATA/$t.tbl" || fail "join $t"
    rm -f "$DATA/chunks/$t.tbl."*
  done
  mv "$DATA/chunks/nation.tbl" "$DATA/chunks/region.tbl" "$DATA/" || fail "nation/region missing"
fi
done_ "$(du -sh "$DATA" | cut -f1), lineitem $(wc -l < "$DATA/lineitem.tbl") rows"

phase run "DuckDB reference, then RapidsSE (22 queries)"
cd "$REPO_DIR/tests/tpch_sf1_correctness/scripts"
TPCH_SCALE=$SF TPCH_SE_PARTITIONS=$PARTS TPCH_SE_THREADS=$THREADS TPCH_SE_SIZE=$SE_SIZE \
TPCH_SE_LOAD_TIMEOUT=14400 TPCH_BUILD_NOTE="RapidsSE built with -O2." \
  python3 -u run_all.py --reference duckdb --data-dir "$DATA" --timeout "$QTIMEOUT" 2>&1 \
  | while IFS= read -r l; do echo "$l" >> "$WORK/run.log"; case "$l" in *"load:"*|*Q[0-9][0-9]*|*round*|*report:*|*DuckDB*|*Error*|*rror:*) status "$l";; esac; done
RC=${PIPESTATUS[0]}
REPORT=$(ls -td "$REPO_DIR"/tests/tpch_sf1_correctness/reports/*/ 2>/dev/null | head -1)
[ -n "$REPORT" ] && cp -r "$REPORT" "$WORK/report" && cp "$REPORT/matrix.md" "$WORK/matrix.md"
done_ "run_all exit $RC"
[ -f "$WORK/matrix.md" ] || fail "no report"
echo "DONE rc=$RC" > "$WORK/result"
status "DONE (run_all exit $RC; exit 1 means not every query passed)"

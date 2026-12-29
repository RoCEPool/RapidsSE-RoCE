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
#   BASE_REF    also build this branch or commit and compare it with REPO_REF on the same
#               machine(s): load, first statement on each table, every query (aws/ab_scale.py)
#               tags:<a>,<b>  instead: no second build, no DuckDB and no run of run_all.py;
#               one load of REPO_REF and the queries with the optimiser switches a, b
#               (/optimiser_off_<name>) all off, then turned on one by one; only the queries
#               whose plan changes are timed, stage by stage (aws/tag_ab.py); rows compared
#               with DuckDB's. tags:<a>,<b>@09,08: only those queries;
#               tags:<a>,<b>@09,08+09:6: and Q09 six more times in each configuration, each run
#               checked against DuckDB with its stage rows and hash join probes
#               tags:<a>@09^09: and the probe of Q09 (aws/probe.py): the cost of every join order, the
#               cheapest order of each starting table run, where the cores are while it runs
#               <ref>::tags:<...>: the comparison with <ref> (both builds, all 22 queries), then
#               the tags part on the same machines
#               starrocks  instead: no second build; after DuckDB and RapidsSE, StarRocks on the same
#               machines and files (aws/starrocks_run.sh); the three in one table of the report
#   TAG_EXTRA   with tags:, job tags added to every configuration, comma separated
#
# A cluster of two nodes (node 1 is this machine and runs this script, DuckDB and the client):
#   NODE2_HOST    ssh target of the second machine, e.g. ubuntu@10.0.1.12 (key-based, no prompt)
#   NODE2_PREFIX  instead of NODE2_HOST: the command prefix that starts node 2 on this host, e.g.
#                 "sudo ip netns exec ns2 sudo -u $USER" (the free dry run: a network namespace)
#   NODE_ADDRS    the addresses the two nodes reach each other at, "addr1,addr2"
#   NODE2_DIR     directory of node 2's own copy of the node files (default $WORK/node2)
# PARTS, THREADS and SE_SIZE are per node; both machines are taken to be the same.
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
NODE2_HOST=${NODE2_HOST:-}
NODE2_PREFIX=${NODE2_PREFIX:-${NODE2_HOST:+ssh -o StrictHostKeyChecking=no -o BatchMode=yes $NODE2_HOST}}
NODE2_DIR=${NODE2_DIR:-$WORK/node2}
NODES=1; [ -n "$NODE2_PREFIX" ] && NODES=2
on2() { printf '%s\n' "$1" | $NODE2_PREFIX bash -s; }    # runs a script on the host of node 2 (ssh or a local prefix)
SUDO=; [ "$(id -u)" = 0 ] || SUDO=sudo

$SUDO mkdir -p "$WORK" && $SUDO chown "$(id -u):$(id -g)" "$WORK"
STATUS=$WORK/status.txt
PHASE=start
status() { echo "$(date -u +%H:%M:%S) [$PHASE] $*" | tee -a "$STATUS"; }
phase() { PHASE=$1; shift; status "begin $*"; PHASE_T0=$(date +%s); }
done_() { status "done in $(( $(date +%s) - PHASE_T0 )) s $*"; }
fail() { status "FAILED: $*"; echo FAILED > "$WORK/result"; exit 1; }

# resource samples every 30 s: used memory, /dev/shm use, load average, disk use of $WORK
( while true; do
    echo "$(date -u +%H:%M:%S) mem_used_gb=$(free -g | awk '/Mem:/ {print $3}') shm_used=$(df -h /dev/shm | awk 'NR==2 {print $3}')" \
         "load=$(cut -d' ' -f1 /proc/loadavg) disk_used=$(df -h "$WORK" | awk 'NR==2 {print $3}')" \
         "rapidsse_rss_gb=$(ps -C rapidsse -o rss= | awk '{s+=$1} END {printf "%.1f", s/1048576}')" \
         "$([ -n "$NODE2_HOST" ] && on2 'echo node2: mem_used_gb=$(free -g | awk "/Mem:/ {print \$3}") load=$(cut -d" " -f1 /proc/loadavg)' 2>/dev/null)" >> "$WORK/res.log"
    sleep 30
  done ) &
SAMPLER=$!
trap 'kill $SAMPLER 2>/dev/null' EXIT

# dbgen takes a whole scale factor (or one below 1): 1.5 silently gives the data of SF1
case "$SF" in *.*) [ "${SF%%.*}" = 0 ] || { PHASE=survey; fail "scale factor $SF: use a whole number (or one below 1)"; };; esac

phase survey "machine survey"
status "cpus=$NCPU mem_gb=$MEM_GB model=$(lscpu | sed -n 's/^Model name: *//p' | head -1)"
status "kernel=$(uname -r) os=$(. /etc/os-release; echo "$PRETTY_NAME")"
status "work_disk=$(df -h "$WORK" | awk 'NR==2 {print $2" total, "$4" free"}') shm=$(df -h /dev/shm | awk 'NR==2 {print $2}')"
status "sf=$SF nodes=$NODES parts=$PARTS threads=$THREADS se_size=$SE_SIZE (per node) qtimeout=$QTIMEOUT"
if [ "$NODES" = 2 ]; then
  [ -n "${NODE_ADDRS:-}" ] || fail "NODE_ADDRS is not set"
  on2 true || fail "node 2 is not reachable through: $NODE2_PREFIX"
  status "node2: $(on2 'echo cpus=$(nproc) mem_gb=$(awk "/MemTotal/ {printf \"%d\", \$2/1048576}" /proc/meminfo) kernel=$(uname -r)')"
  A1=${NODE_ADDRS%%,*}; A2=${NODE_ADDRS##*,}
  on2 "ping -c 1 -W 2 $A1 >/dev/null" && ping -c 1 -W 2 "$A2" >/dev/null && status "the nodes reach each other ($A1, $A2)" \
    || fail "the nodes do not reach each other at $NODE_ADDRS"
  if [ -n "$NODE2_HOST" ]; then
    on2 "sudo mount -o remount,size=$(( MEM_GB * 9 / 10 ))G /dev/shm" && status "node2 shm $(on2 'df -h /dev/shm' | awk 'NR==2 {print $2}')"
  fi
fi
# RapidsSE keeps its data in /dev/shm: make it big enough for SE_SIZE (best effort; a container may refuse)
$SUDO mount -o remount,size=$(( MEM_GB * 9 / 10 ))G /dev/shm 2>/dev/null && status "shm now $(df -h /dev/shm | awk 'NR==2 {print $2}')"
done_

phase deps "packages"
export DEBIAN_FRONTEND=noninteractive
$SUDO apt-get update -qq >> "$WORK/deps.log" 2>&1
$SUDO apt-get install -y -qq build-essential cmake git git-lfs pkg-config autoconf automake libtool bison flex \
    libssl-dev zlib1g-dev uuid-dev openjdk-17-jre-headless python3 python3-pip curl util-linux \
    bc unzip tar gzip xz-utils clang cpio file wget patch rsync perl m4 gawk procps python3-dev binutils gdb \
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

phase build "RapidsSE, -O2 with line tables, $NCPU jobs"
( cd "$REPO_DIR/src" && make -j "$NCPU" \
    CMAKE_ARGS="-DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ -DANTLR_BUILD_CPP_TESTS=OFF" \
    CPPFLAGS="-std=c++17 -w -O2 -g1 -D__LINUX__" CFLAGS="-w -O2" ) > "$WORK/build.log" 2>&1 \
  || { grep -n -B3 -A3 -E '\*\*\*|error:|fatal error|No rule|command not found|CMake Error' "$WORK/build.log" | tail -40 >> "$STATUS"; fail "build (see build.log)"; }
[ -x "$REPO_DIR/bin/rapidsse" ] || fail "bin/rapidsse missing after the build"
done_

if [ "$NODES" = 2 ]; then
  phase node2 "node 2: packages and its own copy of the node files"
  if [ -n "$NODE2_HOST" ]; then
    # node 2 compiles the generated query code itself and runs the same client-less binary
    on2 "export DEBIAN_FRONTEND=noninteractive; sudo apt-get update -qq && sudo apt-get install -y -qq build-essential clang util-linux procps iputils-ping gdb python3" \
      >> "$WORK/deps.log" 2>&1 || fail "packages of node 2 (see deps.log)"
    # node 2 writes its node logs under the same paths as node 1 ($WORK/...), on its own disk
    on2 "sudo mkdir -p $WORK $NODE2_DIR $REPO_DIR/tests/tpch_sf1_correctness/reports && sudo chown \$(id -u):\$(id -g) $WORK $NODE2_DIR && sudo chown -R \$(id -u):\$(id -g) $REPO_DIR/tests/tpch_sf1_correctness/reports" || fail "directories of node 2"
    bash "$REPO_DIR/tests/tpch_sf1_correctness/aws/node_copy.sh" "$NODE2_DIR" "$NODE2_HOST" >> "$WORK/deps.log" 2>&1 || fail "copy to node 2"
  else
    bash "$REPO_DIR/tests/tpch_sf1_correctness/aws/node_copy.sh" "$NODE2_DIR" >> "$WORK/deps.log" 2>&1 || fail "copy for node 2"
  fi
  [ "$(on2 "md5sum < $NODE2_DIR/bin/rapidsse")" = "$(md5sum < "$REPO_DIR/bin/rapidsse")" ] || fail "node 2 does not have the same rapidsse binary"
  export TPCH_SE_NODES=2 TPCH_SE_NODE_ADDRS=$NODE_ADDRS TPCH_SE_NODE_PREFIX_2="$NODE2_PREFIX" TPCH_SE_NODE_DIR_2=$NODE2_DIR
  done_ "same binary on both nodes"
fi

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

# The switches of tags:<...> off and on, the probe and the connection sweep (see BASE_REF above).
# $1: what follows "tags:"; $2: where the report goes.
run_tags() {
  SWITCHES=$1
  TAGS_MATRIX=$2
  # tags:<a>,<b>@<q>,<q>: only those queries (default all 22)
  TAG_QUERIES=
  TAG_REPEAT=
  TAG_PROBE=
  # ...~conns at the end: after a probe, also the queries with other numbers of data connections
  # (one more load a value; not by default: it is a question of its own)
  TAG_CONNS=
  case "$SWITCHES" in *~conns) TAG_CONNS=1; SWITCHES=${SWITCHES%~conns};; esac
  # tags:<a>,<b>@<q>^<q>: and the probe of query q (tag_ab.py --probe: join order costs, forced orders, threads)
  case "$SWITCHES" in *^*) TAG_PROBE=${SWITCHES#*^}; SWITCHES=${SWITCHES%%^*};; esac
  # tags:<a>,<b>@<q>,<q>+<q>:<n>: and run query q n times more in each configuration (tag_ab.py --repeat)
  case "$SWITCHES" in *+*) TAG_REPEAT=${SWITCHES#*+}; SWITCHES=${SWITCHES%%+*};; esac
  case "$SWITCHES" in *@*) TAG_QUERIES=${SWITCHES#*@}; SWITCHES=${SWITCHES%%@*};; esac
  # a group (a.b.c) in the switches: every query is timed, also those whose plan stays the same
  TAG_TIME_ALL=
  case "$SWITCHES" in *.*) TAG_TIME_ALL=--time-all;; esac
  phase tags "one load, the queries with $SWITCHES off and on, the changed plans timed"
  TPCH_SCALE=$SF TPCH_SE_PARTITIONS=$PARTS TPCH_SE_THREADS=$THREADS TPCH_SE_SIZE=$SE_SIZE TPCH_SE_LOAD_TIMEOUT=14400 \
    python3 -u "$REPO_DIR/tests/tpch_sf1_correctness/aws/tag_ab.py" --switches "$SWITCHES" $TAG_TIME_ALL ${TAG_QUERIES:+--queries "$TAG_QUERIES"} ${TAG_REPEAT:+--repeat "$TAG_REPEAT"} ${TAG_PROBE:+--probe "$TAG_PROBE" --time-all} ${TAG_EXTRA:+--extra-tags "$TAG_EXTRA"} --data-dir "$DATA" \
      --out "$WORK/ab" --timeout "$QTIMEOUT" --matrix "$TAGS_MATRIX" 2>&1 \
    | while IFS= read -r l; do echo "$l" >> "$WORK/ab.log"; status "$l"; done
  RC=${PIPESTATUS[0]}
  done_ "tag_ab exit $RC"
  # with a probe and ~conns: the same queries with 16 data connections (tag_ab ran with the default, one a
  # partition), the bytes each machine sends sampled (aws/conn_sweep.py); one load a value
  if [ -n "$TAG_PROBE" ] && [ -n "$TAG_CONNS" ]; then
    phase conns "the queries with SE_DATA_SOCKETS ${CONN_VALUES:-16}: time and send rate"
    TPCH_SCALE=$SF TPCH_SE_PARTITIONS=$PARTS TPCH_SE_THREADS=$THREADS TPCH_SE_SIZE=$SE_SIZE TPCH_SE_LOAD_TIMEOUT=14400 \
      python3 -u "$REPO_DIR/tests/tpch_sf1_correctness/aws/conn_sweep.py" --values "${CONN_VALUES:-16}" ${TAG_QUERIES:+--queries "$TAG_QUERIES"} \
        --data-dir "$DATA" --out "$WORK/ab" --timeout "$QTIMEOUT" 2>&1 \
      | while IFS= read -r l; do echo "$l" >> "$WORK/ab.log"; status "$l"; done
    RC2=${PIPESTATUS[0]}
    [ -f "$WORK/ab/conn_sweep.md" ] && cat "$WORK/ab/conn_sweep.md" >> "$TAGS_MATRIX"
    done_ "conn_sweep exit $RC2"
  fi
}

# <ref>::tags:<...>: the comparison with <ref> first, then the tags part on the same machines
TAGS_AFTER=
case "${BASE_REF:-}" in *::tags:*) TAGS_AFTER=${BASE_REF#*::tags:}; BASE_REF=${BASE_REF%%::tags:*};; esac
# BASE_REF=starrocks: no second build; after the run with DuckDB, StarRocks on the same machines
STARROCKS=${STARROCKS:-0}
[ "${BASE_REF:-}" = starrocks ] && { STARROCKS=1; BASE_REF=; }

if [ -n "${BASE_REF:-}" ] && [ "${BASE_REF#tags:}" != "$BASE_REF" ]; then
  run_tags "${BASE_REF#tags:}" "$WORK/matrix.md"
  echo "DONE rc=$RC" > "$WORK/result"
  status "DONE (tag_ab exit $RC)"
  exit 0
fi

phase run "DuckDB reference (this machine), then RapidsSE on $NODES node(s), 22 queries"
cd "$REPO_DIR/tests/tpch_sf1_correctness/scripts"
TPCH_SCALE=$SF TPCH_SE_PARTITIONS=$PARTS TPCH_SE_THREADS=$THREADS TPCH_SE_SIZE=$SE_SIZE \
TPCH_SE_LOAD_TIMEOUT=14400 TPCH_BUILD_NOTE="RapidsSE built with -O2." TPCH_STAGE_TIMES=1 \
  python3 -u run_all.py --reference duckdb --data-dir "$DATA" --timeout "$QTIMEOUT" 2>&1 \
  | while IFS= read -r l; do echo "$l" >> "$WORK/run.log"; case "$l" in *"load:"*|*"count(*)"*|*"did not come up"*|*Q[0-9][0-9]*|*round*|*report:*|*DuckDB*|*Error*|*rror:*) status "$l";; esac; done
RC=${PIPESTATUS[0]}
REPORT=$(ls -td "$REPO_DIR"/tests/tpch_sf1_correctness/reports/*/ 2>/dev/null | head -1)
[ -n "$REPORT" ] && cp -r "$REPORT" "$WORK/report" && cp "$REPORT/matrix.md" "$WORK/matrix.md"
# DuckDB's operator times and rows of every query (run_reference.py), next to the report
[ -d "$WORK/report" ] && cp -r "$REPO_DIR/tests/tpch_sf1_correctness/reference/duckdb_profile" "$WORK/report/" 2>/dev/null || true
# the log of node 2 next to the report (it is written on node 2's host)
[ "$NODES" = 2 ] && [ -n "$REPORT" ] && for f in $(on2 "ls $REPORT/round*/node2.log $NODE2_DIR/se*.log 2>/dev/null"); do
  on2 "tail -c 2000000 $f" > "$WORK/report/node2_$(basename "$f")" 2>/dev/null; done
done_ "run_all exit $RC"
[ -f "$WORK/matrix.md" ] || fail "no report"

if [ "$STARROCKS" = 1 ]; then
  phase starrocks "StarRocks on $NODES machine(s), the same .tbl files (aws/starrocks_run.sh)"
  # the memory and the cores are StarRocks' now: RapidsSE's nodes go, with their data in /dev/shm
  pkill -x rapidsse 2>/dev/null; [ "$NODES" = 2 ] && on2 'pkill -x rapidsse 2>/dev/null; sleep 3; rm -f /dev/shm/SE_* 2>/dev/null; true'
  sleep 3; rm -f /dev/shm/SE_* 2>/dev/null
  DATA=$DATA WORK=$WORK NODE2_HOST=$NODE2_HOST NODE_ADDRS=${NODE_ADDRS:-} QTIMEOUT=$QTIMEOUT \
    bash "$REPO_DIR/tests/tpch_sf1_correctness/aws/starrocks_run.sh" 2>&1 \
    | while IFS= read -r l; do echo "$l" >> "$WORK/starrocks.log"; status "$l"; done
  if [ -f "$WORK/starrocks/three.md" ]; then
    { echo; cat "$WORK/starrocks/three.md"; } >> "$WORK/matrix.md"
    mkdir -p "$WORK/ab"; cp "$WORK/starrocks/three.md" "$WORK/starrocks/starrocks.json" "$WORK/ab/" 2>/dev/null
    done_ "three engines in the report"
  else
    status "StarRocks did not finish (see starrocks.log)"
  fi
fi

if [ -n "${BASE_REF:-}" ]; then
  phase base "build $BASE_REF to compare with"
  BASE_DIR=$WORK/base
  if [ ! -x "$BASE_DIR/bin/rapidsse" ]; then
    git -C "$REPO_DIR" fetch -q origin "$BASE_REF" 2>/dev/null || true
    BASE_SHA=$(git -C "$REPO_DIR" rev-parse -q --verify "origin/$BASE_REF^{commit}" || git -C "$REPO_DIR" rev-parse -q --verify "$BASE_REF^{commit}") \
      || fail "unknown BASE_REF $BASE_REF"
    GIT_LFS_SKIP_SMUDGE=1 git -C "$REPO_DIR" worktree add -f --detach "$BASE_DIR" "$BASE_SHA" > "$WORK/base_build.log" 2>&1 || fail "worktree of $BASE_REF"
    # the third-party libraries are the same: taken built from the first tree
    for d in antlr/lib antlr/include thrift/lib thrift/include thrift/bin thrift/boost_1_80_0; do
      [ -e "$REPO_DIR/thirdparty/$d" ] && { mkdir -p "$BASE_DIR/thirdparty/$(dirname $d)"; cp -a "$REPO_DIR/thirdparty/$d" "$BASE_DIR/thirdparty/$(dirname $d)/"; }
    done
    ( cd "$BASE_DIR/src" && make -j "$NCPU" \
        CMAKE_ARGS="-DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ -DANTLR_BUILD_CPP_TESTS=OFF" \
        CPPFLAGS="-std=c++17 -w -O2 -g1 -D__LINUX__" CFLAGS="-w -O2" ) >> "$WORK/base_build.log" 2>&1 \
      || { grep -n -E '\*\*\*|error:|fatal error|No rule' "$WORK/base_build.log" | tail -20 >> "$STATUS"; fail "build of $BASE_REF (see base_build.log)"; }
  fi
  BASE2=; HEAD2=
  if [ "$NODES" = 2 ]; then
    BASE2=${NODE2_DIR}_base; HEAD2=$NODE2_DIR
    [ -n "$NODE2_HOST" ] && { on2 "sudo mkdir -p $BASE2 && sudo chown \$(id -u):\$(id -g) $BASE2" || fail "directory of node 2 for $BASE_REF"; }
    NODE_COPY_SRC=$BASE_DIR bash "$REPO_DIR/tests/tpch_sf1_correctness/aws/node_copy.sh" "$BASE2" $NODE2_HOST >> "$WORK/deps.log" 2>&1 || fail "copy of $BASE_REF to node 2"
  fi
  done_ "commit $(git -C "$BASE_DIR" rev-parse --short=10 HEAD)"

  phase ab "$BASE_REF, then $REPO_REF: load, first statements, 22 queries each"
  TPCH_SCALE=$SF TPCH_SE_PARTITIONS=$PARTS TPCH_SE_THREADS=$THREADS TPCH_SE_SIZE=$SE_SIZE TPCH_SE_LOAD_TIMEOUT=14400 \
    TPCH_TIMED_RUNS="${TPCH_TIMED_RUNS:-5}" \
    python3 -u "$REPO_DIR/tests/tpch_sf1_correctness/aws/ab_scale.py" --base "$BASE_DIR" --head "$REPO_DIR" \
      ${BASE2:+--base-node2 "$BASE2" --head-node2 "$HEAD2"} --data-dir "$DATA" --out "$WORK/ab" --timeout "$QTIMEOUT" \
      --labels "$BASE_REF,$REPO_REF" 2>&1 \
    | while IFS= read -r l; do echo "$l" >> "$WORK/ab.log"; case "$l" in base*|head*|*"did not come up"*|*rror*) status "$l";; esac; done
  [ -f "$WORK/ab/ab_scale.md" ] && { echo >> "$WORK/matrix.md"; cat "$WORK/ab/ab_scale.md" >> "$WORK/matrix.md"; done_ "comparison added to the report"; } \
    || status "the comparison did not finish (see ab.log; the partial numbers are in ab/)"
fi
if [ -n "$TAGS_AFTER" ]; then
  RC_ALL=$RC
  run_tags "$TAGS_AFTER" "$WORK/tags_matrix.md"
  [ -f "$WORK/tags_matrix.md" ] && { echo >> "$WORK/matrix.md"; cat "$WORK/tags_matrix.md" >> "$WORK/matrix.md"; }
  RC=$RC_ALL
fi
echo "DONE rc=$RC" > "$WORK/result"
status "DONE (run_all exit $RC; exit 1 means not every query passed)"

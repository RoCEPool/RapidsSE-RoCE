#!/bin/bash
# StarRocks on the machines of a scale run, on the same .tbl files: the third engine of the
# comparison DuckDB (one machine) / RapidsSE / StarRocks (all the machines).
#
#   DATA=/data/tpch WORK=/data NODE2_HOST=ubuntu@10.0.1.12 NODE_ADDRS=10.0.1.11,10.0.1.12 \
#     bash starrocks_run.sh
#
# One frontend and one backend on this machine, one more backend on NODE2_HOST when it is given
# (key-based ssh, as run_scale.sh uses it). Prints one line per step; the result is
# $WORK/starrocks/three.md (the three engines, from the last report of run_all.py) and
# starrocks.json. Run it after run_all.py: it compares its rows with reference/expected_results.
#
#   SR_VERSION   release to download (default 4.0.8)
#   SR_STREAMS   parts of lineitem and orders loaded at once (default 8)
#   SR_BUCKETS   buckets of lineitem and orders (default 96)
#   QTIMEOUT     seconds per query (default 600)
#   SR_KEEP=1    leave the cluster running at the end
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=${WORK:-/data}
DATA=${DATA:-$WORK/tpch}
SR_VERSION=${SR_VERSION:-4.0.8}
SR_STREAMS=${SR_STREAMS:-8}
QTIMEOUT=${QTIMEOUT:-600}
NODE2_HOST=${NODE2_HOST:-}
SR=$WORK/starrocks
PKG=StarRocks-$SR_VERSION-ubuntu-amd64
IP1=$(echo "${NODE_ADDRS:-}" | cut -d, -f1); [ -n "$IP1" ] || IP1=$(hostname -I | awk '{print $1}')
IP2=$(echo "${NODE_ADDRS:-}" | cut -d, -f2)
SSH2="ssh -o StrictHostKeyChecking=no -o BatchMode=yes $NODE2_HOST"

say() { echo "$(date -u +%H:%M:%S) starrocks: $*"; }
die() { say "FAILED: $*"; exit 1; }
t0() { T0=$(date +%s); }
took() { echo "$(( $(date +%s) - T0 )) s"; }

prepare='sudo sysctl -q -w vm.max_map_count=262144 vm.overcommit_memory=1 >/dev/null 2>&1; sudo swapoff -a 2>/dev/null; true'
java_install='command -v java >/dev/null || { sudo apt-get update -qq && sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq openjdk-17-jdk-headless >/dev/null; }; readlink -f "$(command -v java)" | sed "s:/bin/java$::"'

t0
mkdir -p "$SR" || die "cannot make $SR"
JAVA1=$(bash -c "$java_install" | tail -1); [ -x "$JAVA1/bin/java" ] || die "no java on this machine"
bash -c "$prepare"
pip3 install --break-system-packages -q pymysql >/dev/null 2>&1 || pip3 install -q pymysql >/dev/null 2>&1 || die "pip install pymysql"
if [ ! -x "$SR/$PKG/fe/bin/start_fe.sh" ]; then
  curl -fsSL "https://releases.starrocks.io/starrocks/$PKG.tar.gz" -o "$SR/$PKG.tar.gz" || die "download of $PKG.tar.gz"
  tar -C "$SR" -xzf "$SR/$PKG.tar.gz" || die "unpack"
  rm -f "$SR/$PKG.tar.gz"
fi
say "release $SR_VERSION here in $(took), java $("$JAVA1/bin/java" -version 2>&1 | head -1)"

FE=$SR/$PKG/fe; BE=$SR/$PKG/be
mkdir -p "$SR/meta" "$SR/storage1"
grep -q '^priority_networks' "$FE/conf/fe.conf" || printf '\npriority_networks = %s/32\nmeta_dir = %s\n' "$IP1" "$SR/meta" >> "$FE/conf/fe.conf"
be_conf() { printf '\npriority_networks = %s/32\nstorage_root_path = %s\n' "$1" "$2"; }
grep -q '^priority_networks' "$BE/conf/be.conf" || be_conf "$IP1" "$SR/storage1" >> "$BE/conf/be.conf"

t0
JAVA_HOME=$JAVA1 "$FE/bin/start_fe.sh" --daemon > "$SR/fe_start.log" 2>&1
( ulimit -n 65535 2>/dev/null; JAVA_HOME=$JAVA1 "$BE/bin/start_be.sh" --daemon > "$SR/be_start.log" 2>&1 )
BACKENDS="$IP1"
if [ -n "$NODE2_HOST" ]; then
  [ -n "$IP2" ] || die "NODE_ADDRS has no address of the second machine"
  JAVA2=$($SSH2 "$java_install" | tail -1); [ -n "$JAVA2" ] || die "no java on the second machine"
  $SSH2 "$prepare; sudo mkdir -p $SR/storage2 $SR/$PKG && sudo chown -R \$(id -u):\$(id -g) $SR" || die "directories on the second machine"
  tar -C "$SR/$PKG" --exclude=be/log --exclude=be/conf/be.conf --exclude=be/bin/be.pid -cf - be | $SSH2 "tar -C $SR/$PKG -xf - && mkdir -p $SR/$PKG/be/log" || die "copy of the backend to the second machine"
  { grep -v '^priority_networks\|^storage_root_path' "$BE/conf/be.conf"; be_conf "$IP2" "$SR/storage2"; } | $SSH2 "cat > $SR/$PKG/be/conf/be.conf" || die "be.conf of the second machine"
  $SSH2 "ulimit -n 65535 2>/dev/null; JAVA_HOME=$JAVA2 $SR/$PKG/be/bin/start_be.sh --daemon > $SR/be_start.log 2>&1" || die "start of the second backend"
  BACKENDS="$IP1 $IP2"
fi
export SR_FE=$IP1
python3 - "$BACKENDS" <<'EOF' || die "the cluster did not come up (logs in $FE/log, $BE/log)"
import sys, time, pymysql, os
want = sys.argv[1].split()
con = None
for k in range(120):
    try:
        con = pymysql.connect(host=os.environ['SR_FE'], port=9030, user='root', password='', autocommit=True)
        break
    except Exception:
        time.sleep(2)
if con is None:
    sys.exit(1)
cur = con.cursor()
for ip in want:
    try:
        cur.execute('alter system add backend "%s:9050"' % ip)
    except Exception as e:
        if 'already' not in str(e).lower() and 'exist' not in str(e).lower():
            print(e)
for k in range(150):
    cur.execute('show backends')
    cols = [d[0] for d in cur.description]
    alive = [dict(zip(cols, r)).get('Alive') for r in cur.fetchall()]
    if len(alive) >= len(want) and all(str(a).lower() == 'true' for a in alive):
        sys.exit(0)
    time.sleep(2)
sys.exit(1)
EOF
say "cluster up in $(took): frontend $IP1, backends $BACKENDS"

python3 -u "$HERE/starrocks.py" tables || die "create tables"
python3 -u "$HERE/starrocks.py" load "$DATA" "$SR_STREAMS" || die "load"
python3 -u "$HERE/starrocks.py" analyze || die "analyze"
python3 -u "$HERE/starrocks.py" queries "$SR" "$QTIMEOUT" || die "queries"
RC=0
if [ "${SR_KEEP:-0}" != 1 ]; then
  "$BE/bin/stop_be.sh" > /dev/null 2>&1; "$FE/bin/stop_fe.sh" > /dev/null 2>&1
  [ -n "$NODE2_HOST" ] && $SSH2 "$SR/$PKG/be/bin/stop_be.sh" > /dev/null 2>&1
fi
say "DONE"
exit $RC

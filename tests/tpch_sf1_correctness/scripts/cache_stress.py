#!/usr/bin/env python3
"""Readers in parallel with loads: what the caches hold must follow every change.

  cache_stress.py [rounds]          (TPCH_SE_NODES / TPCH_SE_PARTITIONS as for the other scripts)

The column cache, the join snapshots, the hash-join tables and the plan caches are all checked
against a count of the data changes, and are built by several partitions and statements at the
same time without a common lock (ColCache.cpp). Each round loads more rows into a table, then runs a scan, an
aggregate and two joins on it from several clients at once: every answer must be exactly that of
the rows loaded so far. A stale cache shows as the answer of an earlier round.
CACHE_STRESS_DURING_LOAD=1 also runs readers while the load runs (they must neither fail nor hang).
"""
import os, sys, tempfile, threading, time
# several statements at once need threads: with the two of the other scripts the node's jobs wait for
# each other for ever (four clients, two threads: no statement ends)
os.environ['TPCH_SE_THREADS'] = str(max(8, int(os.environ.get('TPCH_SE_THREADS', '8'))))
import run_rapidsse as se

N = 30000          # rows of t per round
M = 500            # rows of u (loaded once); t.k is spread over 0..M-1
READERS = 4


def engine_context(why, at=None):
    """What the engine logs of every node say around an error: printed at once (the logs rotate), so
    that a failure seen once in a CI run leaves the place it came from."""
    script = ('cd %s 2>/dev/null || exit 0; for f in se_0.log se.log; do [ -f "$f" ] || continue; '
              'echo "--- $f: $(wc -l < "$f") lines"; '
              'grep -n -i -E -B12 -A6 "INTERNAL|RASSERT|ASSERT|NEVER_REACH|exception|terminate|signal|backtrace" "$f" | tail -160; '
              'done; echo "--- at the time of the failure (%s)"; '
              'cat se_0.log se.log 2>/dev/null | grep -F "%s" | grep -v "non-hibernating" | tail -150; '
              'echo "--- last lines of se.log"; tail -40 se.log 2>/dev/null')
    print('==== engine logs after: %s' % why, flush=True)
    for i in range(se.NODES):
        print('==== node %d (%s)' % (i + 1, se.node_dir(i)), flush=True)
        try:
            # the ten seconds of the failure (the log lines start with "[date HH:MM:SS]")
            ten = (at or time.strftime('%H:%M:%S'))[:7]
            out = se.on_node(i, script % (se.node_dir(i), ten, ' ' + ten), capture_output=True, timeout=60).stdout
        except Exception as e:      # the diagnosis must not hide the failure
            out = 'could not read: %s' % e
        print(out[-20000:], flush=True)


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 5
    d = tempfile.mkdtemp()
    fu = os.path.join(d, 'u.tbl')
    open(fu, 'w').write(''.join('%d|%d|\n' % (i, i % 7) for i in range(M)))
    se.start_nodes(os.path.join(d, 'node.log'))
    se.shell('create table cs_t (a integer not null, k integer not null, v integer);\n'
             'create table cs_u (k integer not null, g integer);\n'
             'create index cs_t_k on cs_t (k);\ncreate index cs_u_k on cs_u (k);\n'
             'load cs_u "%s" <field_delimiter> = "|";' % fu, 120)
    queries = {
        'count': 'select count(*) from cs_t;',
        'sum': 'select sum(v) from cs_t where k < 250;',
        'join': 'select count(*), sum(t.v) from cs_t t, cs_u u where t.k = u.k and u.g = 3;',
        'group': 'select u.g, count(*) from cs_t t, cs_u u where t.k = u.k group by u.g order by u.g;',
    }
    bad = []
    rows = []       # (a, k, v) loaded so far, kept as totals only
    tot = {'n': 0, 'sum_lt250': 0, 'join_n': 0, 'join_v': 0, 'group': [0] * 7}
    for r in range(rounds):
        f = os.path.join(d, 't%d.tbl' % r)
        with open(f, 'w') as h:
            for i in range(N):
                a = r * N + i
                k = (a * 7919) % M
                v = a % 1000
                h.write('%d|%d|%d|\n' % (a, k, v))
                tot['n'] += 1
                if k < 250:
                    tot['sum_lt250'] += v
                if k % 7 == 3:
                    tot['join_n'] += 1
                    tot['join_v'] += v
                tot['group'][k % 7] += 1
        # readers while the load runs: no failure, no hang (their answers are of some moment of the load)
        stop = threading.Event()
        errs = []
        err_at = []

        def reader(i):
            while not stop.is_set():
                for name, q in queries.items():
                    rc, out, dt = se.shell(q, 120)
                    if rc != 0 or 'rror' in out:
                        err_at.append(time.strftime('%H:%M:%S'))
                        errs.append('%s during the load of round %d at %s (rc %d): %s' % (
                            name, r + 1, time.strftime('%H:%M:%S'), rc, out[:400].replace('\n', ' ')))
        # CACHE_STRESS_DURING_LOAD=1: also readers on the table while it is loaded
        ths = [threading.Thread(target=reader, args=(i,)) for i in range(2 if os.environ.get('CACHE_STRESS_DURING_LOAD') == '1' else 0)]
        for t in ths:
            t.start()
        se.shell('load cs_t "%s" <field_delimiter> = "|";' % f, 600)
        stop.set()
        for t in ths:
            t.join()
        bad += errs
        if errs:
            engine_context('; '.join(errs[:3]), err_at[0])
        # after the load: every client, at the same time, gets the rows loaded so far
        want = {'count': ['%d' % tot['n']], 'sum': ['%d' % tot['sum_lt250']],
                'join': ['%d,%d' % (tot['join_n'], tot['join_v'])],
                'group': ['%d,%d' % (g, tot['group'][g]) for g in range(7)]}
        got = {}

        def check(i):
            for name, q in queries.items():
                out = se.shell(q, 120)[1]
                g = [l.strip() for l in out.splitlines() if l.strip() and not l.startswith('"')]
                got[(i, name)] = g
        ths = [threading.Thread(target=check, args=(i,)) for i in range(READERS)]
        for t in ths:
            t.start()
        for t in ths:
            t.join()
        wrong = sorted(set(name for (i, name), g in got.items() if g != want[name]))
        print('  round %d: %d rows, %d answers, %s%s' % (r + 1, tot['n'], len(got), 'all right' if not wrong else 'WRONG: ' + ', '.join(wrong),
              '' if not errs else '; %d failures during the load' % len(errs)), flush=True)
        if wrong:
            engine_context('wrong answers in round %d: %s' % (r + 1, ', '.join(wrong)))
        for name in wrong:
            bad.append('round %d %s: got %s, want %s' % (r + 1, name, [g for (i, n), g in got.items() if n == name][0][:3], want[name][:3]))
    alive = se.alive()
    se.stop()
    if not alive:
        bad.append('a node died')
    print('cache stress: %s' % ('PASS' if not bad else 'FAIL'))
    for b in bad[:10]:
        print('  ' + b)
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()

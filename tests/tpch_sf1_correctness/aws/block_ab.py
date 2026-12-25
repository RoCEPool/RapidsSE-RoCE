#!/usr/bin/env python3
"""One build, one load: the 22 queries with one switch off, then with it on, one block after the other.

  block_ab.py --switch join_hash_memory --data-dir DIR --out DIR [--timeout S] [--matrix FILE]

For a switch whose effect outlives a statement (/optimiser_off_join_hash_memory: the join hashes a
node keeps), where the configurations cannot take turns as in tag_ab.py.

  DuckDB      loads the data, runs each query three times: its rows and its best time
  off         1. every query in its turn: the first run (rows checked), TURN_RUNS timed, the stages
              2. every query again now that all have run: TIMED_RUNS timed, the stages
  on          1. every query once (rows checked; what the node keeps is made anew)
              2. as off 2
"off 2" against "on 2" is the switch; "off 1" against "off 2" is what running all the queries
does to each. The stage runs also collect how each partition's hash join probed (scan, walk,
replay), the join hashes made or refused and the memory of the nodes. Writes <out>/block_ab.json
after every query and <out>/block_ab.md.
"""
import argparse, json, os, re, statistics, sys, time
from decimal import Decimal

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'scripts'))
import common as c
import run_rapidsse as se
from ab_scale import run_with_stages, new_log_lines, log_lines, join_hashes, pct

try:
    ORDER_BY = json.load(open(os.path.join(c.QUERIES, 'order_by.json')))
except Exception:
    ORDER_BY = {}
TURN_RUNS = 2


def stmt_of(q):
    return open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read().strip().rstrip(';')


def modes_of(lines):
    out = {}
    for l in lines:
        m = re.search(r'hash join: .*: (\w+)\s*$', l) or re.search(r'hash join: (scan) of', l)
        if m:
            out[m.group(1)] = out.get(m.group(1), 0) + 1
    return out


def memory():
    out = []
    for i in range(se.NODES):
        t = se.on_node(i, "grep -E '^(MemTotal|MemAvailable|AnonPages|AnonHugePages|Shmem):' /proc/meminfo", capture_output=True).stdout or ''
        out.append({m.group(1): int(m.group(2)) >> 10 for m in re.finditer(r'(\w+):\s+(\d+) kB', t)})
    return out


def timed(q, tags, runs, timeout):
    ph = {}
    keep, se.TIMED_RUNS = se.TIMED_RUNS, runs
    try:
        best = se.engine_time(tags + stmt_of(q), timeout, ph)
    finally:
        se.TIMED_RUNS = keep
    d = {'best_ms': best, 'runs_ms': ph.pop('runs', [])}
    ph.pop('sched', None)
    d['phases_ms'] = {k: round(v, 1) for k, v in ph.items() if isinstance(v, (int, float))}
    if se.alive():
        rs = run_with_stages(stmt_of(q), timeout, tags='/hash_join_trace\n' + tags, pattern='hash join')
        d['stages'], d['modes'] = rs[3], modes_of(rs[4])
    return d


def report(r):
    duck = r.get('duckdb_ms') or {}
    P = [('off1', 'off, in turn'), ('off2', 'off, after all'), ('on2', 'on, after all')]
    md = ['## /optimiser_off_%s: off and on, one block after the other on one load' % r['switch'], '',
          '%d node(s), scale factor %g, %s partitions a node. "off" = with the tag (as before the change). Best of %d timed runs in turn, of %d after all 22 had run. Load %.1f s.'
          % (se.NODES, c.SCALE, os.environ.get('TPCH_SE_PARTITIONS', '?'), TURN_RUNS, se.TIMED_RUNS, r.get('load_seconds', 0)), '',
          '| Query | DuckDB, ms | %s | on against off, after all | runs off / on | rows as DuckDB (off, on) |' % ' | '.join('%s, ms' % l for _, l in P),
          '|---|---:|---:|---:|---:|---:|---|---|']
    tot = {k: 0 for k in ('duck', 'off1', 'off2', 'on2')}
    med = [0, 0]
    n = 0
    for q in c.QIDS:
        b = {k: ((r['pass'].get(k) or {}).get(q) or {}) for k, _ in P}
        v = [b[k].get('best_ms') for k, _ in P]
        if None not in v:
            n += 1
            for (k, _), x in zip(P, v):
                tot[k] += x
            tot['duck'] += duck.get(q, 0)
            med[0] += statistics.median(b['off2']['runs_ms'])
            med[1] += statistics.median(b['on2']['runs_ms'])
        ra, rb = b['off2'].get('runs_ms') or [], b['on2'].get('runs_ms') or []
        apart = ra and rb and (max(ra) < min(rb) or max(rb) < min(ra))
        md.append('| Q%s | %s | %s | %s | %s / %s%s | %s, %s |' % (
            q, duck.get(q, '-'), ' | '.join('-' if x is None else str(x) for x in v), pct(v[1], v[2]) if None not in v[1:] else '',
            ra, rb, ' **apart**' if apart else '', r['rows'].get('off', {}).get(q, '-'), r['rows'].get('on', {}).get(q, '-')))
    md += ['| **Total** of %d | **%d** | **%d** | **%d** | **%d** | **%s** | medians %.0f / %.0f (%s) | |' % (
        n, tot['duck'], tot['off1'], tot['off2'], tot['on2'], pct(tot['off2'], tot['on2']), med[0], med[1], pct(med[0], med[1]))]
    if tot['duck'] and n:
        md += ['', 'Against DuckDB on one of the machines: ' + ', '.join('%s %.2f' % (l, tot[k] / tot['duck']) for k, l in P)]
    for name, title in (('off', 'off'), ('on', 'on')):
        jh = r['join_hash'].get(name) or {}
        if jh:
            md += ['', '### Join hashes made, %s (limit %s MB a node)' % (title, max(x['limit_mb'] for x in jh.values())), '',
                   '| Index | first in | partitions that kept one | refused | MB made | why: during |', '|---|---|---:|---:|---:|---|']
            for k, x in sorted(jh.items()):
                md.append('| %s | %s | %d | %d | %.0f | %s |' % (k, x['first_in'], x['kept'], x['not_used'], x['kb'] / 1024.0,
                                                               '; '.join('%s: %s' % (w, ', '.join(sorted(set(v)))) for w, v in sorted(x['why'].items()))))
    md += ['', '### Stages: handler time summed over the partitions, ms (those of 1000 ms or more in a pass)', '',
           '| Query | stage | rows | %s | probes: %s |' % (' | '.join(l for _, l in P), ' / '.join(l for _, l in P)), '|---|---|---:|---:|---:|---:|---|']
    for q in c.QIDS:
        s = [((r['pass'].get(k) or {}).get(q) or {}) for k, _ in P]
        first = True
        for k in sorted(set(x for d in s for x in (d.get('stages') or {}))):
            w = [(d.get('stages') or {}).get(k) for d in s]
            if max((x[0] for x in w if x), default=0) < 1000:
                continue
            md.append('| Q%s | %s | %s | %s | %s |' % (q, k, next(x[1] for x in w if x), ' | '.join('%.0f' % x[0] if x else '-' for x in w),
                                                    ' / '.join(str(d.get('modes') or {}) for d in s) if first else ''))
            first = False
    md += ['', '### Memory of the nodes, MB', ''] + ['- %s: %s' % kv for kv in r['memory'].items()]
    return '\n'.join(md) + '\n'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--switch', required=True)
    ap.add_argument('--data-dir', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--timeout', type=int, default=3600)
    ap.add_argument('--matrix', default='')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    r = {'switch': a.switch, 'pass': {}, 'rows': {'off': {}, 'on': {}}, 'join_hash': {'off': {}, 'on': {}}, 'memory': {}}

    def save():
        json.dump(r, open(os.path.join(a.out, 'block_ab.json'), 'w'), indent=1)
        text = report(r)
        for p in [os.path.join(a.out, 'block_ab.md')] + ([a.matrix] if a.matrix else []):
            open(p, 'w').write(text)

    t0 = time.time()
    ref = {}
    try:
        import duckdb
        import run_reference as rr
        con = duckdb.connect()
        for t, create, insert in rr.load_statements(a.data_dir):
            con.execute(create)
            con.execute(insert)
        r['duckdb_ms'] = {}
        for q in c.QIDS:
            best = None
            for _ in range(3):
                t1 = time.time()
                rows = con.execute(rr.query_sql(q)).fetchall()
                ms = int(round((time.time() - t1) * 1000))
                best = ms if best is None else min(best, ms)
            ref[q] = [['NULL' if v is None else str(v) for v in row] for row in rows]
            r['duckdb_ms'][q] = best
        con.close()
        print('DuckDB: 22 queries, best of three, total %d ms' % sum(r['duckdb_ms'].values()), flush=True)
    except Exception as e:
        print('no DuckDB reference: %s' % e, flush=True)
    counts = se.start(a.data_dir, os.path.join(a.out, 'block_ab_node.log'))
    r['row_counts'], r['load_seconds'] = counts, se.LOAD_SECONDS[-1]
    r['memory']['after the load'] = memory()
    print('load %.1f s' % r['load_seconds'], flush=True)

    def check(q, name, tags):
        rc, text, dt = se.shell(tags + stmt_of(q) + ';', a.timeout)
        if rc or 'rror' in text[:300]:
            v = 'ERROR ' + text[:200].replace('\n', ' ')
        elif q not in ref:
            v = 'not checked'
        else:
            try:
                ok, msg = c.compare([list(map(str, x)) for x in se.parse_rows(text)], ref[q], ORDER_BY.get(q), Decimal('0.01'))
                v = 'yes' if ok else 'NO: %s' % msg
            except Exception as e:
                v = 'NO: %s' % e
        r['rows'][name][q] = v
        return int(dt * 1000), v

    for name, tags in (('off', '/optimiser_off_%s\n' % a.switch), ('on', '')):
        for k in (1, 2):
            p = r['pass'].setdefault('%s%d' % (name, k), {})
            for q in c.QIDS:
                n0 = log_lines()
                d = p[q] = {}
                if k == 1:
                    d['first_wall_ms'], ok = check(q, name, tags)
                    if name == 'off' and se.alive():
                        d.update(timed(q, tags, TURN_RUNS, a.timeout))
                    note = 'rows as DuckDB: %s' % ok
                else:
                    d.update(timed(q, tags, se.TIMED_RUNS, a.timeout))
                    note = ''
                join_hashes(r['join_hash'][name], new_log_lines(n0, 'joinHash made'), q + (' again' if k == 2 else ''))
                print('%s%d Q%s: first %s ms, best %s ms %s' % (name, k, q, d.get('first_wall_ms', '-'), d.get('best_ms', '-'), note), flush=True)
                save()
                if not se.alive():
                    print('a node died on Q%s (%s%d)' % (q, name, k), flush=True)
                    se.stop()
                    return 1
            r['memory']['%s, pass %d' % (name, k)] = memory()
            print('%s%d total: %s ms, %d s so far' % (name, k, sum(x.get('best_ms') or 0 for x in p.values()), time.time() - t0), flush=True)
    se.stop()
    r['seconds'] = round(time.time() - t0)
    save()
    print('done in %d s' % r['seconds'], flush=True)
    return 0 if all(v == 'yes' for x in r['rows'].values() for v in x.values()) else 1


if __name__ == '__main__':
    sys.exit(main())

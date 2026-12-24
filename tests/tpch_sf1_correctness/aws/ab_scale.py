#!/usr/bin/env python3
"""Two builds of RapidsSE on the same machine(s), at any scale: load, first touch, queries.

  ab_scale.py --base DIR --head DIR --data-dir DIR --out DIR [--base-node2 DIR --head-node2 DIR]

DIR is a tree with a built node (DIR/bin/rapidsse, commands, src: aws/node_copy.sh makes one).
The harness of THIS checkout drives both (client, cluster start by TPCH_SE_NODES and the other
TPCH_SE_* variables); on a cluster --base-node2 / --head-node2 are the trees of node 2 on its host.
For each tree, one after the other: start, load, the first count(*) of every table, then every
query once (the first run after the load: it also decodes columns into the cache and compiles the
code), TPCH_TIMED_RUNS timed runs with their phases, and one run with /stageTimes for the time of
each stage (TPCH_STAGE_TIMES=0: not that run). No result is compared here: run_all.py
checks the results of the head against the reference.
Writes <out>/ab_scale.json and <out>/ab_scale.md (base, head, change for the load, the first
statements and each query).
"""
import argparse, json, os, re, sys, time
import statistics

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'scripts'))
import common as c
import run_rapidsse as se


def log_lines():
    return [int((se.on_node(i, 'cat %s/se.log 2>/dev/null | wc -l' % se.node_dir(i), capture_output=True).stdout or '0').strip() or 0)
            for i in range(se.NODES)]


def new_log_lines(n0, pattern):
    """The lines of each node's log written since the counts n0 (log_lines()) that match the
    grep pattern, every node's in one list. When a log was started anew (se.log -> se_0.log)
    the end of the old one is read too."""
    n1 = log_lines()
    out = []
    for i in range(se.NODES):
        d = se.node_dir(i)
        if n1[i] >= n0[i]:
            cmd = 'tail -n +%d %s/se.log 2>/dev/null' % (n0[i] + 1, d)
        else:
            cmd = '(tail -n +%d %s/se_0.log 2>/dev/null; cat %s/se.log 2>/dev/null)' % (n0[i] + 1, d, d)
        text = se.on_node(i, cmd + ' | grep -a -E %s' % shlex_quote(pattern), capture_output=True).stdout
        out += text.splitlines()
    return out


def shlex_quote(s):
    import shlex
    return shlex.quote(s)


def stages_of(lines):
    """Per stage, from the "stageTime" lines of one run (every partition of every node):
    [handler ms summed over the partitions, rows, the most ms of one partition, when the stage
    started and ended (ms from the start of the first stage: the first call of any partition,
    the end of the last call of any partition), and with a build that reports them: when
    the last rows came to any partition (ms), the most ms one partition spent in the calls
    without rows (the marker at the end of the rows: a hash join probes there)]."""
    st = {}
    for l in lines:
        m = re.search(r'stageTime (\S+) (\d+) us calls (\d+) rows (\d+)(?: first (\d+) last (\d+))?(?: rowslast (\d+) marks (\d+))?', l)
        if not m:
            continue
        us = int(m.group(2))
        d = st.setdefault(m.group(1), [0.0, 0, 0.0, None, None, None, 0.0])
        if m.group(7):
            if int(m.group(7)):
                d[5] = int(m.group(7)) if d[5] is None else max(d[5], int(m.group(7)))
            d[6] = max(d[6], int(m.group(8)) / 1000.0)
        d[0] += us / 1000.0
        d[1] += int(m.group(4))
        d[2] = max(d[2], us / 1000.0)
        if m.group(5):
            f, e = int(m.group(5)), int(m.group(6))
            d[3] = f if d[3] is None else min(d[3], f)
            d[4] = e if d[4] is None else max(d[4], e)
    t0 = min((v[3] for v in st.values() if v[3] is not None), default=None)
    out = {}
    for k, v in sorted(st.items()):
        span = [round((v[3] - t0) / 1000.0, 1), round((v[4] - t0) / 1000.0, 1)] if t0 is not None and v[3] is not None else [None, None]
        out[k] = [round(v[0], 1), v[1], round(v[2], 1)] + span
        if t0 is not None and v[5] is not None:      # the last rows came (ms), the longest marker time of a partition (ms)
            out[k] += [round((v[5] - t0) / 1000.0, 1), round(v[6], 1)]
    return out


def run_with_stages(stmt, timeout, tags='', pattern=None, keep_stage_lines=False):
    """One run with /stageTimes (and tags): (rc, text, seconds, stages, the log lines matching
    pattern, of every node)."""
    n0 = log_lines()
    rc, text, dt = se.shell('/stageTimes\n' + tags + stmt + ';', timeout)
    time.sleep(1)
    pat = 'stageTime ' + ('|' + pattern if pattern else '')
    lines = new_log_lines(n0, pat)
    return rc, text, dt, stages_of(lines), [l for l in lines if keep_stage_lines or 'stageTime ' not in l]


def stage_times(stmt, timeout):
    """One more run with the job tag /stageTimes: per stage, the handler time summed over the
    partitions of both nodes (ms), the rows it handled, the most of one partition (ms), and
    when it started and ended (ms from the first stage's start). Read from the engine logs."""
    return run_with_stages(stmt, timeout)[3]


def node_joins(lines):
    """The broadcasts whose rows a node stored once (IndexTree.cpp, NodeJoin; one line a node and
    stage when the stage goes): rows, buffers, ms the threads that brought them spent storing
    (summed), ms the table took, the threads that made it, the partitions that probed it."""
    out = []
    for l in sorted(set(lines)):                # (two nodes on one machine write one log, read once a node)
        m = re.search(r'nodeJoin stored (\d+) rows of (\d+) buffers in (\d+) us .*table made in (\d+) us by (\d+) thread\(s\), probed by (\d+)', l)
        if m:
            out.append({'rows': int(m.group(1)), 'buffers': int(m.group(2)), 'store_ms': round(int(m.group(3)) / 1000.0, 1),
                        'table_ms': round(int(m.group(4)) / 1000.0, 1), 'threads': int(m.group(5)), 'partitions': int(m.group(6))})
    return out


def join_hashes(acc, lines, q):
    """The join hashes made (lines of SE_JOINHASH_TRACE=1), added to acc: by table.column, how
    many partitions kept theirs and how many were refused, their KB, why they were made (first,
    or again: epoch, root, rows) and during which query first."""
    for l in sorted(set(lines)):
        m = re.search(r'joinHash made \((\w+)\) (\S+) entries (\d+): (\d+) KB, (kept|NOT USED); (\d+) MB were in use of (\d+)', l)
        if not m:
            continue
        a = acc.setdefault(m.group(2), {'kept': 0, 'not_used': 0, 'kb': 0, 'why': {}, 'first_in': 'Q' + q, 'limit_mb': int(m.group(7))})
        a['kept' if m.group(5) == 'kept' else 'not_used'] += 1
        a['kb'] += int(m.group(4))
        w = m.group(1) + (' (not used)' if m.group(5) != 'kept' else '')
        a['why'].setdefault(w, []).append('Q' + q)


def end_of(lines):
    """Where the execution of the run with /phaseTimes /stageTimes went, ms: from "executing" to
    the first stage call, the stage calls, from the last stage call to "executed", and what the
    operators spent freeing their structures (opFree lines: only those of 0.2 ms or more are
    written; summed over the partitions, and the longest one). The phase marks carry the clock
    of the stage times ("realtime"). None when the marks are not there (an older engine)."""
    marks, first, last, free = [], None, None, []
    for l in lines:
        m = re.search(r'\[phase\] \S+ (J\d+\.\d+) (\w+) [\d.]+.* realtime (\d+)', l)
        if m:
            marks.append((m.group(1), m.group(2), int(m.group(3)) / 1000.0))
        m = re.search(r'stageTime \S+ \d+ us calls \d+ rows \d+ first (\d+) last (\d+)', l)
        if m:
            f, e = int(m.group(1)) / 1000.0, int(m.group(2)) / 1000.0
            first = f if first is None else min(first, f)
            last = e if last is None else max(last, e)
        m = re.search(r'opFree \w+ \S+ ptn -?\d+ took (\d+) us', l)
        if m:
            free.append(int(m.group(1)) / 1000.0)
    jobs = [j for j, p, t in marks if p == 'optimise_start']
    if not jobs or first is None:
        return None
    t0 = [t for j, p, t in marks if j == jobs[-1] and p == 'executing']
    t1 = [t for j, p, t in marks if j == jobs[-1] and p == 'executed']
    if not t0 or not t1:
        return None
    return {'execute': round(t1[-1] - t0[0], 1), 'before': round(first - t0[0], 1), 'stages': round(last - first, 1),
            'after': round(t1[-1] - last, 1), 'free_sum': round(sum(free), 1), 'free_max': round(max(free, default=0.0), 1)}


def run_tree(name, tree, tree2, data_dir, out, timeout):
    os.environ['TPCH_SE_NODE_DIR_1'] = tree
    if tree2:
        os.environ['TPCH_SE_NODE_DIR_2'] = tree2
    se.ENGINE_LOG = os.path.join(tree, 'se.log')
    res = {'tree': tree, 'queries': {}}
    t0 = time.time()
    counts = se.start(data_dir, os.path.join(out, 'ab_%s_node.log' % name))
    res['rows'] = counts
    res['load_seconds'] = se.LOAD_SECONDS[-1]
    res['count_seconds'] = dict(se.COUNT_SECONDS)
    print('%s: load %.1f s, first count(*) %s' % (name, res['load_seconds'], res['count_seconds']), flush=True)
    for q in c.QIDS:
        stmt = open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read().strip().rstrip(';')
        nq0 = log_lines()
        rc, text, dt = se.shell(stmt + ';', timeout)
        d = {'first_wall_ms': int(dt * 1000), 'first_ok': rc == 0 and 'rror' not in text[:200]}
        if d['first_ok'] and se.alive():
            ph = {}
            d['best_ms'] = se.engine_time(stmt, timeout, ph)
            d['runs_ms'] = ph.pop('runs', [])
            d['sched'] = ph.pop('sched', None)          # the scheduler's statistics (phase_times.py)
            d['phases_ms'] = {k: round(v, 1) for k, v in ph.items()}
            if os.environ.get('TPCH_STAGE_TIMES', '1') != '0' and se.alive():
                rs = run_with_stages(stmt, timeout, tags='/phaseTimes\n', pattern=r'\[phase\]|opFree |nodeJoin ', keep_stage_lines=True)
                d['stages'] = rs[3]
                d['end'] = end_of(rs[4])
                d['node_join'] = node_joins(rs[4])
        else:
            d['error'] = text[:200].replace('\n', ' ')
        join_hashes(res.setdefault('join_hash', {}), new_log_lines(nq0, 'joinHash made'), q)
        res['queries'][q] = d
        print('%s Q%s: first %d ms, best %s ms %s' % (name, q, d['first_wall_ms'], d.get('best_ms'), d.get('error', '')), flush=True)
        json.dump(res, open(os.path.join(out, 'ab_scale_%s.partial.json' % name), 'w'), indent=1)
        if not se.alive():
            res['died_on'] = q
            print('%s: a node died on Q%s' % (name, q), flush=True)
            break
    # Once more, now that every query has run: the stage times of each again. A query is timed
    # above when only those before it have run; what the later ones leave behind (join hashes
    # made again, the caches full) shows here (2026-12-24: Q09 2.8 s in turn, 4.2 s afterwards).
    if os.environ.get('TPCH_STAGE_TIMES', '1') != '0' and se.alive() and 'died_on' not in res:
        for q in c.QIDS:
            d = res['queries'].get(q)
            if not d or not d.get('first_ok'):
                continue
            stmt = open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read().strip().rstrip(';')
            nq0 = log_lines()
            ph = {}
            keep, se.TIMED_RUNS = se.TIMED_RUNS, 2
            try:
                d['again_ms'] = se.engine_time(stmt, timeout, ph)
            finally:
                se.TIMED_RUNS = keep
            d['again_stages'] = run_with_stages(stmt, timeout)[3]
            join_hashes(res.setdefault('join_hash', {}), new_log_lines(nq0, 'joinHash made'), q + ' again')
            if not se.alive():
                break
        print('%s: every query once more after all had run' % name, flush=True)
    se.stop()
    res['seconds'] = round(time.time() - t0)
    return res


def pct(a, b):
    return '%+.0f%%' % ((b / a - 1) * 100) if a and b else ''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--base', required=True)
    ap.add_argument('--head', required=True)
    ap.add_argument('--base-node2', default='')
    ap.add_argument('--head-node2', default='')
    ap.add_argument('--data-dir', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--timeout', type=int, default=3600)
    ap.add_argument('--labels', default='base,head')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    lb, lh = a.labels.split(',')
    r = {}
    r['base'] = run_tree('base', os.path.abspath(a.base), a.base_node2, a.data_dir, a.out, a.timeout)
    r['head'] = run_tree('head', os.path.abspath(a.head), a.head_node2, a.data_dir, a.out, a.timeout)
    json.dump(r, open(os.path.join(a.out, 'ab_scale.json'), 'w'), indent=1)
    b, h = r['base'], r['head']
    md = ['## RapidsSE: %s against %s on the same machine(s)' % (lb, lh), '',
          '%s. Scale factor %g. Each build loaded the data and ran the queries itself, one build after the other.'
          % (se.NODES == 1 and 'One node' or '%d nodes' % se.NODES, c.SCALE), '',
          '| | %s | %s | change |' % (lb, lh), '|---|---:|---:|---:|',
          '| Load, s | %.1f | %.1f | %s |' % (b['load_seconds'], h['load_seconds'], pct(b['load_seconds'], h['load_seconds']))]
    for t in b['count_seconds']:
        x, y = b['count_seconds'].get(t), h['count_seconds'].get(t)
        if x is not None and y is not None:
            md.append('| First count(*) of %s after the load, s | %.1f | %.1f | %s |' % (t, x, y, pct(x, y)))
    md += ['', '| Query | %s first, ms | %s first, ms | change | %s best, ms | %s best, ms | change |' % (lb, lh, lb, lh),
           '|---|---:|---:|---:|---:|---:|---:|']
    tot = [0, 0, 0, 0]
    for q in c.QIDS:
        x, y = b['queries'].get(q, {}), h['queries'].get(q, {})
        fx, fy, bx, by = x.get('first_wall_ms'), y.get('first_wall_ms'), x.get('best_ms'), y.get('best_ms')
        if None not in (fx, fy, bx, by):
            for i, v in enumerate((fx, fy, bx, by)):
                tot[i] += v
        md.append('| Q%s | %s | %s | %s | %s | %s | %s |' % (q, fx if fx is not None else x.get('error', '-')[:30], fy if fy is not None else '-',
                                                          pct(fx, fy), bx if bx is not None else '-', by if by is not None else '-', pct(bx, by)))
    md.append('| **Total** (queries timed on both) | **%d** | **%d** | **%s** | **%d** | **%d** | **%s** |'
              % (tot[0], tot[1], pct(tot[0], tot[1]), tot[2], tot[3], pct(tot[2], tot[3])))
    # The runs behind "best": the best of a few runs moves by itself (TPC-H Q01 at SF100 on two
    # machines, the same code on two days: 714 to 785 ms and 630 to 713 ms), so a change is only
    # a change when the runs of the two builds do not overlap.
    md += ['', '### The timed runs: median and range, ms', '',
           '| Query | %s median | %s range | %s median | %s range | change of the median | |' % (lb, lb, lh, lh),
           '|---|---:|---|---:|---|---:|---|']
    mt = [0.0, 0.0]
    for q in c.QIDS:
        rx, ry = b['queries'].get(q, {}).get('runs_ms') or [], h['queries'].get(q, {}).get('runs_ms') or []
        if not rx or not ry:
            continue
        mx, my = statistics.median(rx), statistics.median(ry)
        mt[0] += mx
        mt[1] += my
        overlap = min(rx) <= max(ry) and min(ry) <= max(rx)
        md.append('| Q%s | %.0f | %d to %d | %.0f | %d to %d | %s | %s |' % (q, mx, min(rx), max(rx), my, min(ry), max(ry), pct(mx, my),
                                                                    'the runs overlap' if overlap else ''))
    md.append('| **Total** | **%.0f** | | **%.0f** | | **%s** | |' % (mt[0], mt[1], pct(mt[0], mt[1])))
    md += ['', '### The run with the stage times: where its execution went, ms', '',
           '| Query | %s execute | before the first stage call | after the last | freeing (sum / longest) | %s execute | before | after | freeing (sum / longest) |' % (lb, lh),
           '|---|---:|---:|---:|---|---:|---:|---:|---|']
    for q in c.QIDS:
        ex, ey = b['queries'].get(q, {}).get('end'), h['queries'].get(q, {}).get('end')
        def cells(e):
            return '%.0f | %.0f | %.0f | %.0f / %.0f' % (e['execute'], e['before'], e['after'], e['free_sum'], e['free_max']) if e else '- | - | - | -'
        if ex or ey:
            md.append('| Q%s | %s | %s |' % (q, cells(ex), cells(ey)))
    nj = [(q, n, x) for n, r in ((lb, b), (lh, h)) for q in c.QIDS for x in r['queries'].get(q, {}).get('node_join') or []]
    if nj:
        md += ['', '### Broadcasts whose rows a node stored once (one line a node and stage)', '',
               '| Query | build | rows | buffers | storing, ms summed over the threads | the table, ms | threads | partitions that probed it |',
               '|---|---|---:|---:|---:|---:|---:|---:|']
        for q, n, x in nj:
            md.append('| Q%s | %s | %d | %d | %.1f | %.1f | %d | %d |' % (q, n, x['rows'], x['buffers'], x['store_ms'], x['table_ms'], x['threads'], x['partitions']))
    for n, r in ((lb, b), (lh, h)):
        jh = r.get('join_hash') or {}
        if jh:
            md += ['', '### Join hashes made, %s (limit %s MB a node)' % (n, max(x['limit_mb'] for x in jh.values())), '',
                   '| Index | first in | partitions that kept one | refused | MB kept | made again (why: during) |', '|---|---|---:|---:|---:|---|']
            for k, x in sorted(jh.items()):
                again = '; '.join('%s: %s' % (w, ', '.join(sorted(set(v)))) for w, v in sorted(x['why'].items()) if not w.startswith('first') or 'not used' in w)
                md.append('| %s | %s | %d | %d | %.0f | %s |' % (k, x['first_in'], x['kept'], x['not_used'], x['kb'] / 1024.0, again))
    rows = []
    for q in c.QIDS:
        for n, r in ((lb, b), (lh, h)):
            d = r['queries'].get(q, {})
            s0, s1 = d.get('stages') or {}, d.get('again_stages') or {}
            ch = ['%s %.0f -> %.0f' % (k, s0[k][0], s1[k][0]) for k in sorted(s0)
                  if k in s1 and max(s0[k][0], s1[k][0]) >= 1000 and (s1[k][0] > 1.25 * s0[k][0] or s0[k][0] > 1.25 * s1[k][0])]
            if d.get('again_ms') and d.get('best_ms') and (ch or abs(d['again_ms'] - d['best_ms']) > 0.15 * d['best_ms']):
                rows.append('| Q%s | %s | %.0f | %.0f | %s | %s |' % (q, n, d['best_ms'], d['again_ms'], pct(d['best_ms'], d['again_ms']), ', '.join(ch)))
    if rows:
        md += ['', '### Run again after all 22 had run: the queries that changed (best of two; stages: handler ms in turn -> afterwards)', '',
               '| Query | build | in turn, ms | afterwards, ms | change | stages that changed by more than a quarter |', '|---|---|---:|---:|---:|---|'] + rows
    md += ['', '### Stages: handler time summed over the partitions (ms), the five largest of each build', '',
           '| Query | %s stages, ms | %s largest | %s stages, ms | %s largest |' % (lb, lb, lh, lh), '|---|---:|---|---:|---|']
    def top(st):
        return ', '.join('%s %.0f (%d rows)' % (k, v[0], v[1]) for k, v in sorted(st.items(), key=lambda kv: -kv[1][0])[:5])
    for q in c.QIDS:
        sx, sy = b['queries'].get(q, {}).get('stages'), h['queries'].get(q, {}).get('stages')
        if sx or sy:
            md.append('| Q%s | %s | %s | %s | %s |' % (q, '%.0f' % sum(v[0] for v in sx.values()) if sx else '-', top(sx) if sx else '-',
                                                    '%.0f' % sum(v[0] for v in sy.values()) if sy else '-', top(sy) if sy else '-'))
    md += ['', 'First: the first run of the query after the load as the client sees it (it includes the client, about half '
           'a second, the decoding of the columns it reads into the cache and the compile of its code). Best: the '
           'best of the timed runs, time in the engine.', '']
    open(os.path.join(a.out, 'ab_scale.md'), 'w').write('\n'.join(md))
    print('\n'.join(md))


if __name__ == '__main__':
    main()

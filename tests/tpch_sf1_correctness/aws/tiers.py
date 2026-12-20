#!/usr/bin/env python3
"""The gap to DuckDB taken apart, on one machine.

DuckDB, RapidsSE as one node, and RapidsSE as several nodes on this same host (the same cores
and memory in all), so that each step says what it costs:

  DuckDB -> 1 node            the engine itself (no distribution)
  1 node -> n nodes, one host  the distributed structure (casts between nodes, merges), no network
  n nodes, one host -> n hosts the network (the two-machine run of run_scale.sh, not run here)

  tiers.py --data-dir D --out OUT --configs 1x24,2x12 [--threads 48] [--size-gb 280] [--runs 3]

A config is <nodes>x<partitions per node>; the threads (and the memory) of the host are shared out
evenly between its nodes. For each config the nodes are started on this host, the data loaded, and
every query run once to warm up, timed (run_rapidsse.engine_time: the best of its runs, the client left
out, with the phases) and once more with /stageTimes
(every stage's work, rows, start and end: aws/ab_scale.py). The rows of each query are compared
between the configs. DuckDB's times are those of the reference run of this machine
(reference/expected_results/source.json), its operators those of reference/duckdb_profile.

Writes OUT/tiers_<config>.json after every query (a run that stops keeps what it measured),
OUT/tiers.json and OUT/tiers.md.
"""
import argparse
import hashlib
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SUITE = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(SUITE, 'scripts'))
sys.path.insert(0, HERE)


def child(cfg, data_dir, out, timeout, runs):
    """One config, in its own process (run_rapidsse reads the node layout from the environment
    when it is imported)."""
    import common as c
    import run_rapidsse as se
    import ab_scale as ab
    path = os.path.join(out, 'tiers_%s.json' % cfg)
    res = {'config': cfg, 'nodes': se.NODES, 'partitions_per_node': se.PARTITIONS,
           'threads_per_node': se.THREADS, 'queries': {}}
    t0 = time.time()
    res['rows'] = se.start(data_dir, os.path.join(out, 'tiers_%s_node.log' % cfg))
    res['load_seconds'] = se.LOAD_SECONDS[-1] if se.LOAD_SECONDS else round(time.time() - t0, 1)
    print('%s: load %.1f s' % (cfg, res['load_seconds']), flush=True)
    for q in (os.environ.get('TIERS_QUERIES') or ','.join(c.QIDS)).split(','):
        stmt = open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read().strip().rstrip(';')
        r = {}
        try:
            rc, text, dt = se.shell(stmt + ';', timeout)          # warm-up (and the plan made)
            r['first_ms'] = round(dt * 1000, 1)
            # the engine's time (the JDBC client left out: about half a second of every call, more
            # than most SF1 queries) and its phases, best of the timed runs (run_rapidsse.engine_time)
            ph = {}
            r['best_ms'] = se.engine_time(stmt, timeout, ph)
            r['runs_ms'] = ph.pop('runs', [])
            r['sched'] = ph.pop('sched', None)
            r['phases_ms'] = {k: round(v, 1) for k, v in ph.items()}
            lines = sorted(l for l in text.splitlines() if l.strip())
            r['rows'] = max(len(lines) - 1, 0)
            r['rows_md5'] = hashlib.md5('\n'.join(lines).encode()).hexdigest()
            r['error'] = 'rror' in text[:400] and text[:300] or None
            r['stages'] = ab.run_with_stages(stmt, timeout)[3]
            r['stage_ops'] = stage_ops(se, stmt, timeout)
        except Exception as e:      # noqa: BLE001 (a hung node, a timeout: go on with the next)
            r['error'] = str(e)[:300]
            if not se.alive():
                se.start(data_dir, os.path.join(out, 'tiers_%s_node.log' % cfg))
        res['queries'][q] = r
        print('%s Q%s %s ms%s' % (cfg, q, r.get('best_ms'), (' ERROR ' + r['error'][:80]) if r.get('error') else ''),
              flush=True)
        json.dump(res, open(path, 'w'), indent=1)
    se.stop()
    return res


def stage_ops(se, stmt, timeout):
    """The operators of every stage of the query's pipeline as the run-time optimiser made it
    (one more run with /optimiser_trace): {'S05': ['IndexJoin lineitem IxL_PARTKEY', ...]}."""
    import re
    log = se.ENGINE_LOG
    n0 = sum(1 for _ in open(log, errors='replace')) if os.path.exists(log) else 0
    se.shell('/optimiser_trace\n' + stmt + ';', timeout)
    time.sleep(0.5)                 # the engine writes its log lines after the result is sent
    lines = []
    if os.path.exists(log):
        with open(log, errors='replace') as f:
            # the log stamps the time into the text wherever a write starts, also inside a line
            lines = [re.sub(r'\[\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\] ?', '', l.rstrip('\n'))
                     for i, l in enumerate(f) if i >= n0]
    try:
        a = max(i for i, l in enumerate(lines) if 'Optimised pipeline' in l)
        b = next(i for i, l in enumerate(lines) if i > a and 'End of optimised pipeline' in l)
    except (ValueError, StopIteration):
        return {}
    ops, cur = {}, None
    for l in lines[a:b]:
        m = re.match(r'\s*stage (\S+) on ', l)
        if m:
            cur = ops.setdefault(m.group(1), [])
            continue
        m = re.match(r'\s*(?://)?\s*\|?\s*([A-Z][A-Za-z]+)(\s+[A-Za-z_]\w*)?(\s+[A-Za-z_]\w*)?', l)
        if cur is not None and m and m.group(1) not in ('PdsRow',):
            cur.append(' '.join(x.strip() for x in m.groups() if x and not x.strip().startswith('type')))
    return ops


def stage_line(st):
    """The three stages with the most work: name work(ms, summed over partitions)/most of one
    partition, and when the last one ended."""
    if not st:
        return ''
    top = sorted(st.items(), key=lambda kv: -kv[1][0])[:3]
    end = max((v[4] for v in st.values() if v[4] is not None), default=0)
    return '; '.join('%s %.0f/%.0f' % (k, v[0], v[2]) for k, v in top) + '; end %.0f' % end


def report(out, cfgs, duck):
    res = {cfg: json.load(open(os.path.join(out, 'tiers_%s.json' % cfg))) for cfg in cfgs
           if os.path.exists(os.path.join(out, 'tiers_%s.json' % cfg))}
    cfgs = [c for c in cfgs if c in res]
    qids = sorted(set(q for r in res.values() for q in r['queries']))
    md = ['## The gap to DuckDB on one machine', '',
          'Same host for every column. A config is nodes x partitions per node; the threads of the '
          'host are shared out between its nodes. ms = the engine\'s time, best of the timed runs (the JDBC client left out).', '']
    hdr = '| Query | DuckDB | ' + ' | '.join(cfgs) + ' | ' + ' | '.join(
        ['%s / DuckDB' % cfgs[0]] + ['%s / %s' % (cfgs[i], cfgs[i - 1]) for i in range(1, len(cfgs))]) + ' | rows |'
    md += [hdr, '|' + '---|' * (hdr.count('|') - 1)]
    tot = {c: 0.0 for c in cfgs}
    totd = 0.0
    for q in qids:
        row = ['Q%s' % q, '%.0f' % duck.get(q, 0)]
        vals = []
        for c in cfgs:
            v = res[c]['queries'].get(q, {}).get('best_ms')
            vals.append(v)
            row.append('-' if v is None else '%.0f' % v)
        if all(v is not None for v in vals):
            for c, v in zip(cfgs, vals):
                tot[c] += v
            totd += duck.get(q, 0)
        ratios = []
        if vals[0] and duck.get(q):
            ratios.append('%.1f' % (vals[0] / duck[q]))
        else:
            ratios.append('-')
        for i in range(1, len(cfgs)):
            ratios.append('%.2f' % (vals[i] / vals[i - 1]) if vals[i] and vals[i - 1] else '-')
        md5s = set(res[c]['queries'].get(q, {}).get('rows_md5') for c in cfgs)
        row += ratios + ['same' if len(md5s) == 1 and None not in md5s else '**differ**']
        md.append('| ' + ' | '.join(row) + ' |')
    row = ['**Total**', '%.0f' % totd] + ['%.0f' % tot[c] for c in cfgs]
    row += ['%.2f' % (tot[cfgs[0]] / totd) if totd else '-']
    row += ['%.2f' % (tot[cfgs[i]] / tot[cfgs[i - 1]]) if tot[cfgs[i - 1]] else '-' for i in range(1, len(cfgs))]
    md += ['| ' + ' | '.join(row + ['']) + ' |', '']
    md += ['### Stages: the three with the most work (ms summed over the partitions / most of one partition) '
           'and when the last stage ended', '',
           '| Query | ' + ' | '.join(cfgs) + ' |', '|' + '---|' * (len(cfgs) + 1)]
    for q in qids:
        md.append('| Q%s | ' % q + ' | '.join(stage_line(res[c]['queries'].get(q, {}).get('stages')) for c in cfgs) + ' |')
    md += ['', 'Load (s): ' + ', '.join('%s %.1f' % (c, res[c].get('load_seconds', 0)) for c in cfgs), '']
    json.dump({'duckdb_ms': duck, 'configs': res}, open(os.path.join(out, 'tiers.json'), 'w'), indent=1)
    open(os.path.join(out, 'tiers.md'), 'w').write('\n'.join(md) + '\n')
    print('\n'.join(md), flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--data-dir', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--configs', default='1x2,2x1')
    ap.add_argument('--threads', type=int, default=os.cpu_count() or 2, help='threads of the host, shared out')
    ap.add_argument('--size-gb', type=int, default=0, help='RapidsSE memory of the host, shared out (0: as set)')
    ap.add_argument('--timeout', type=int, default=3600)
    ap.add_argument('--runs', type=int, default=3)
    ap.add_argument('--child', default='')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    if a.child:
        child(a.child, a.data_dir, a.out, a.timeout, a.runs)
        return
    cfgs = [x.strip() for x in a.configs.split(',') if x.strip()]
    for cfg in cfgs:
        n, p = (int(x) for x in cfg.split('x'))
        env = dict(os.environ)
        env.update({'TPCH_SE_NODES': str(n), 'TPCH_SE_PARTITIONS': str(p),
                    'TPCH_SE_THREADS': str(max(1, a.threads // n)), 'TPCH_SE_NODE_ADDRS': ''})
        for k in [k for k in env if k.startswith('TPCH_SE_NODE_PREFIX_') or k.startswith('TPCH_SE_NODE_DIR_')]:
            del env[k]        # every node a process of this host, from this checkout
        if a.size_gb:
            env['TPCH_SE_SIZE'] = '%dGB' % max(1, a.size_gb // n)
        print('== %s: %d node(s) x %d partitions, %s threads each' % (cfg, n, p, env['TPCH_SE_THREADS']), flush=True)
        subprocess.run([sys.executable, '-u', os.path.abspath(__file__), '--data-dir', a.data_dir, '--out', a.out,
                        '--timeout', str(a.timeout), '--runs', str(a.runs), '--child', cfg], env=env)
    src = os.path.join(SUITE, 'reference', 'expected_results', 'source.json')
    duck = {}
    if os.path.exists(src):
        duck = {k: float(v) for k, v in json.load(open(src)).get('times_ms', {}).items()}
    report(a.out, cfgs, duck)


if __name__ == '__main__':
    main()

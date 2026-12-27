#!/usr/bin/env python3
"""One build, one load: the 22 queries with optimiser switches on and off, at any scale.

  tag_ab.py --switches scale_aware_cost,join_ptn --data-dir DIR --out DIR [--timeout S]

The switches are names of job tags /optimiser_off_<name>. Configuration 0 has all of them off
(as before the changes they guard), configuration k has the first k on. So a comparison of two
changes in one build costs one build and one load instead of a build and a load per change.
a.b.c is a group of switches that are turned on together.

Phase 1, every query: one run per configuration with the optimiser trace. It gives the pipeline
the optimiser made (the plan), the first run's time and the rows.
Phase 2, only the queries whose plan differs between configurations: the configurations take
turns, TPCH_TIMED_RUNS rounds of one timed run each (engine time, phases), then one run per
configuration with /stageTimes (handler time and rows of every stage).

The rows of every configuration are compared with those of configuration 0. Writes
<out>/tag_ab.json after every query, <out>/tag_ab.md and, with --matrix, the same text to that
file as the run goes (the status loop of the AWS run fetches it).
"""
import argparse, json, os, re, subprocess, sys, time
from decimal import Decimal

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'scripts'))
import common as c
import run_rapidsse as se
from ab_scale import stage_times, run_with_stages
import probe

try:
    ORDER_BY = json.load(open(os.path.join(c.QUERIES, 'order_by.json')))
except Exception:
    ORDER_BY = {}


def configs(switches):
    out = []
    # (a.b.c is a group: switches that are turned on together)
    for k in range(len(switches) + 1):
        tags = ''.join('/optimiser_off_%s\n' % x for s in switches[k:] for x in s.split('.'))
        label = 'all off' if k == 0 else '+' + switches[k - 1]
        out.append((label, tags))
    return out


TRACE_LINES = []   # the optimiser's lines about join filters and repartitioned GROUP BYs of the last traced run


def traced_run(stmt, tags, timeout):
    """Run with the optimiser trace: (rc, text, seconds, plan lines or None)."""
    first_line = stmt.split('\n')[0].strip()
    rc, text, dt = se.shell(tags + '/optimiser_trace\n' + stmt + ';', timeout)
    plan = None
    TRACE_LINES.clear()
    # (the engine starts its log anew when it is long, se.log -> se_0.log: read the old one first)
    logs = [os.path.join(os.path.dirname(se.ENGINE_LOG), 'se_0.log'), se.ENGINE_LOG]
    tr = []
    for p in logs:
        if os.path.exists(p):
            with open(p, errors='replace') as f:
                tr += [re.sub(r'\[\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\] ?', '', l.rstrip('\n')) for l in f]
    try:
        s0 = max(i for i, l in enumerate(tr) if '<stmt> = ' in l and first_line in l)
        # the main pipeline: the last optimised pipeline of the statement (the stages that fill
        # join filters are optimised first, in a pipeline of their own)
        ends = [i for i, l in enumerate(tr) if i > s0 and 'End of optimised pipeline' in l]
        b = ends[-1]
        a = max(i for i, l in enumerate(tr) if s0 < i < b and 'Optimised pipeline' in l)
        plan = tr[a:b + 1]
        TRACE_LINES.extend(l for l in tr[s0:] if l.startswith(('join filter', 'repart_gbyagg', 'the stages that fill')))
    except (IndexError, StopIteration, ValueError):
        pass
    return rc, text, dt, plan


def plan_shape(plan):
    """The lines that make the plan: stages, scans, joins, casts (not the generated details)."""
    if not plan:
        return None
    keep = re.compile(r'stage [SR]\d+|^\s*(//)?\s*\|?\s*(Scan|IndexScan|IndexJoin|KeyExists|KeyNotExists|HashJoin)\b|\|\s*next')
    return [re.sub(r'\s+', ' ', l).strip() for l in plan if keep.search(l)]


def rows_of(text):
    try:
        return se.parse_rows(text)
    except Exception:
        return text.strip().split('\n')[-50:]


def stage_cell(v):
    s = '%.0f ms, %d rows' % (v[0], v[1])
    if len(v) >= 5:
        s += '; max %.0f' % v[2]
        if v[3] is not None:
            s += '; %.0f-%.0f' % (v[3], v[4])
        if len(v) >= 7:
            s += '; rows till %.0f; end work max %.0f' % (v[5], v[6])
        if len(v) >= 8:
            s += '; helped %.0f' % v[7]
    return s


def pct(a, b):
    return '%+.0f%%' % ((b / a - 1) * 100) if a and b else ''


def gone(text=''):
    """Is a node gone? A node that failed stays a process for seconds while it writes its call stacks: a statement
    that lost its connection says so before that."""
    return not se.alive() or 'Socket unexpectedly closed' in text or 'Could not connect to SE node' in text


IMAGE_BASE = 0x555555554000   # of ./rapidsse: the nodes run without address randomisation (setarch -R)


def crash_frames(node_log, out, name):
    """What the nodes wrote when they failed (Engine.cpp, vRawFrames), with the source lines of the frames; the
    text also goes to crash_<name>.txt."""
    text = []
    time.sleep(10)        # (the other threads that fail write theirs)
    for i in range(se.NODES):
        log = node_log if i == 0 else node_log.replace('.log', '%d.log' % (i + 1))
        x = se.on_node(i, "grep -a -A60 'RAW FRAMES signal' %s | tail -n 1500; echo '-- last lines'; tail -c 3000 %s; "
                          "echo; echo '-- kernel'; (sudo -n dmesg || dmesg) 2>/dev/null | grep -i 'oom\\|segfault\\|killed process' | tail -5"
                       % (log, log), capture_output=True)
        got = x.stdout if isinstance(x.stdout, str) else (x.stdout or b'').decode(errors='replace')
        text.append('===== node %d\n%s' % (i + 1, got))
    text = '\n'.join(text)
    adrs = []
    for m in re.finditer(r'rapidsse\([^)]*\)\[0x([0-9a-f]+)\]', text):
        a = int(m.group(1), 16) - IMAGE_BASE
        if a > 0 and a not in adrs:
            adrs.append(a)
    if adrs:
        exe = os.path.join(se.node_dir(0), 'bin', 'rapidsse')
        try:
            lines = subprocess.run(['addr2line', '-Cfpe', exe] + [hex(a - 1) for a in adrs[:400]], capture_output=True,
                                   text=True, timeout=600).stdout.splitlines()
            text += '\n===== lines\n' + '\n'.join('0x%x %s' % (a + IMAGE_BASE, l) for a, l in zip(adrs, lines)) + '\n'
        except Exception as e:
            text += '\nno source lines: %s\n' % e
    with open(os.path.join(out, 'crash_%s.txt' % name), 'w') as f:
        f.write(text)
    k = text.find('RAW FRAMES signal')
    return text[k:k + 6000] if k >= 0 else text[-3000:]


def report(r, cfgs):
    lab = [l for l, _ in cfgs]
    # (a query a node died in has fewer results than configurations)
    r = dict(r, queries={q: dict(d, cfg=list(d['cfg']) + [{}] * (len(lab) - len(d['cfg']))) for q, d in r['queries'].items()})
    md = ['## Optimiser switches on one build: %s' % ', '.join(lab[1:]), '',
          '%s, scale factor %g, %s partitions per node. Configuration "all off" has every switch off; each next one '
          'turns one more on. "First" is the first run of each configuration (with the optimiser trace; the first '
          'configuration also decodes the columns into the cache). Only the queries whose plan differs were timed '
          '(best of %d, the configurations taking turns).'
          % (se.NODES == 1 and 'One node' or '%d nodes' % se.NODES, c.SCALE, os.environ.get('TPCH_SE_PARTITIONS', '?'),
             se.TIMED_RUNS_AB), '',
          'Load %.1f s.' % r.get('load_seconds', 0), '',
          'Nodes died: %s.' % ('; '.join(x['on'] for x in r['deaths']) if r.get('deaths') else 'never'), '',
          '| Query | plan differs | ' + ' | '.join('%s first, ms' % l for l in lab) + ' | ' +
          ' | '.join('%s best, ms' % l for l in lab) + ' | change of the last | rows as "all off" | rows as DuckDB |',
          '|---|---|' + '---:|' * (2 * len(lab)) + '---:|---|---|']
    tot = [0] * len(lab)
    timed = 0
    for q in c.QIDS:
        d = r['queries'].get(q)
        if not d:
            continue
        best = [d['cfg'][i].get('best_ms') for i in range(len(lab))]
        if d.get('differs') and None not in best:
            timed += 1
            for i, v in enumerate(best):
                tot[i] += v
        md.append('| Q%s | %s | %s | %s | %s | %s | %s |' % (
            q, 'yes' if d.get('differs') else 'no',
            ' | '.join(str(d['cfg'][i].get('first_wall_ms', '-')) for i in range(len(lab))),
            ' | '.join(str(b) if b is not None else '-' for b in best),
            pct(best[0], best[-1]) if None not in best else '',
            'yes' if all(d['cfg'][i].get('rows_equal', True) for i in range(len(lab))) else
            'NO: ' + ', '.join(lab[i] for i in range(len(lab)) if not d['cfg'][i].get('rows_equal', True)),
            ', '.join('%s: %s' % (lab[i], d['cfg'][i].get('duckdb', '-')) for i in range(len(lab)))
            if any(d['cfg'][i].get('duckdb', 'equal') != 'equal' for i in range(len(lab))) else
            ('yes' if any('duckdb' in d['cfg'][i] for i in range(len(lab))) else '-')))
    if timed:
        md.append('| **Total** of the %d timed queries | |%s %s | **%s** | |' % (
            timed, ' |' * len(lab), ' | '.join('**%d**' % t for t in tot), pct(tot[0], tot[-1])))
        md += ['', 'Change of each configuration against "all off" on the timed queries: ' +
               ', '.join('%s %s' % (lab[i], pct(tot[0], tot[i])) for i in range(1, len(lab)))]
    duck = r.get('duckdb_ms') or {}
    both = [q for q in c.QIDS if q in duck and None not in [x.get('best_ms') for x in (r['queries'].get(q) or {'cfg': [{}]})['cfg']]]
    if both:
        md += ['', '### Against DuckDB on one of the machines (best of three), ms', '', '| Query | DuckDB | ' + ' | '.join(lab) + ' | runs |',
               '|---|---:|' + '---:|' * len(lab) + '---|']
        for q in both:
            md.append('| Q%s | %d | %s | %s |' % (q, duck[q], ' | '.join(str(x['best_ms']) for x in r['queries'][q]['cfg']),
                                                 ' / '.join(str(x.get('runs_ms')) for x in r['queries'][q]['cfg'])))
        t = [sum(r['queries'][q]['cfg'][i]['best_ms'] for q in both) for i in range(len(lab))]
        td = sum(duck[q] for q in both)
        md.append('| **Total** of %d | **%d** | %s | |' % (len(both), td, ' | '.join('**%d** (%.2f)' % (x, x / td) for x in t)))
    md += ['', '### Stages of the timed queries: handler time summed over the partitions (ms), rows', '']
    for q in c.QIDS:
        d = r['queries'].get(q)
        if not d or not d.get('differs'):
            continue
        md += ['#### Q%s' % q, '', 'Each cell: handler ms summed over the partitions, rows; the most ms of one partition; '
               'when the stage ran, ms from the start of the first stage (first call to end of the last call); when its last rows came; the most ms one partition spent at the end of its rows (a hash join probes there).', '',
               '| Stage | ' + ' | '.join(lab) + ' |', '|---|' + '---:|' * len(lab)]
        names = sorted(set(k for i in range(len(lab)) for k in (d['cfg'][i].get('stages') or {})))
        for k in names:
            md.append('| %s | %s |' % (k, ' | '.join(
                stage_cell(d['cfg'][i]['stages'][k]) if k in (d['cfg'][i].get('stages') or {}) else '-'
                for i in range(len(lab)))))
        tr = [(lab[i], d['cfg'][i].get('trace')) for i in range(len(lab)) if d['cfg'][i].get('trace')]
        if tr:
            md += ['', 'Optimiser lines (join filters, repartitioned GROUP BYs):', '']
            for l_, lines in tr:
                md += ['- %s: %s' % (l_, '; '.join(sorted(set(lines))))]
        md += ['', '<details><summary>plans</summary>', '']
        for i in range(len(lab)):
            md += ['%s:' % lab[i], '```'] + (d['cfg'][i].get('plan') or ['(none)']) + ['```']
        md += ['</details>', '']
    for q, per in (r.get('repeat') or {}).items():
        md += ['### Q%s run again (%s)' % (q, 'each run checked against DuckDB; stage rows; hash join probes by kind'), '']
        for i in range(len(lab)):
            runs = per[i] if i < len(per) else []
            bad = sum(1 for x in runs if x.get('duckdb', 'equal') != 'equal')
            md += ['- %s: %d runs, %d not as DuckDB' % (lab[i], len(runs), bad)]
            for x in runs:
                md += ['  - %d ms, %s, %s, %s' % (x['ms'], 'right' if x.get('duckdb', 'equal') == 'equal' else 'WRONG',
                                                 x.get('hash_join_modes'), ', '.join('%s %d' % kv for kv in x['stage_rows'].items()))]
                for l in x.get('join_filter_lines') or []:
                    md += ['    - %s' % l]
        md += ['']
    for x in r.get('deaths') or []:
        md += ['### A node died: %s' % x['on'], '', '```', x['frames'], '```', '']
    for pr in r.get('probes') or []:
        md += [probe.report(pr)]
    return '\n'.join(md) + '\n'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--switches', required=True, help='names of /optimiser_off_<name> tags, comma separated')
    ap.add_argument('--data-dir', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--timeout', type=int, default=3600)
    ap.add_argument('--matrix', default='', help='also write the report here as the run goes')
    ap.add_argument('--queries', default='', help='only these, e.g. 09,02 (default all 22)')
    ap.add_argument('--no-duckdb', action='store_true', help='no DuckDB reference rows')
    ap.add_argument('--repeat', default='', help='e.g. 09:6: after the rest, each configuration runs the query '
                    'that many times more with /stageTimes, each run checked against DuckDB, with the rows of its '
                    'stages and the engine lines about join filters and hash joins (an intermittent wrong result)')
    ap.add_argument('--time-all', action='store_true', help='time every query, also those whose plan is the same')
    ap.add_argument('--probe', default='', help='e.g. 09: after the rest, why this query is slow: the cost of every '
                    'join order, the cheapest order of each starting table run, the stages per partition, the '
                    'processor time and the call stacks of the threads (probe.py)')
    ap.add_argument('--repeat-tags', default='/hash_join_trace', help='job tags of the repeated runs')
    ap.add_argument('--extra-tags', default='', help='job tags added to every configuration, e.g. /join_bloom_any')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    cfgs = configs([s for s in a.switches.split(',') if s])
    if a.extra_tags:
        extra_all = ''.join('%s\n' % t for t in a.extra_tags.split(',') if t)
        cfgs = [(label, tags + extra_all) for label, tags in cfgs]
    qids = [q.zfill(2) for q in a.queries.split(',') if q] or c.QIDS
    se.TIMED_RUNS_AB = int(os.environ.get('TPCH_TIMED_RUNS', '3'))
    se.TIMED_RUNS = 1
    r = {'switches': a.switches, 'configs': cfgs, 'queries': {}}

    def save():
        # (every row of every result made the file 2 MB and more: the first 30 are kept, and the
        # samples of the rows that differ)
        slim = dict(r, queries={q: {k: v for k, v in d.items() if k != 'rows_first'} for q, d in r['queries'].items()})
        json.dump(slim, open(os.path.join(a.out, 'tag_ab.json'), 'w'), indent=1)
        text = report(r, cfgs)
        open(os.path.join(a.out, 'tag_ab.md'), 'w').write(text)
        if a.matrix:
            open(a.matrix, 'w').write(text)

    t0 = time.time()
    # DuckDB's rows of the same queries on the same data, before RapidsSE loads it (its memory is freed)
    ref = {}
    if not a.no_duckdb:
        try:
            import duckdb
            sys.path.insert(0, os.path.join(HERE, '..', 'scripts'))
            import run_reference as rr
            con = duckdb.connect()
            t1 = time.time()
            for t, create, insert in rr.load_statements(a.data_dir):
                con.execute(create)
                con.execute(insert)
            r['duckdb_load_seconds'] = round(time.time() - t1, 1)
            for q in qids:
                best = None
                for _ in range(3):
                    t2 = time.time()
                    rows = con.execute(rr.query_sql(q)).fetchall()
                    ms = int(round((time.time() - t2) * 1000))
                    best = ms if best is None else min(best, ms)
                r.setdefault('duckdb_ms', {})[q] = best
                ref[q] = [['NULL' if v is None else str(v) for v in row] for row in rows]
            con.close()
            print('DuckDB: %d queries, best of three, total %d ms, load %.1f s' % (len(ref), sum(r['duckdb_ms'].values()), r['duckdb_load_seconds']), flush=True)
        except Exception as e:
            print('no DuckDB reference: %s' % e, flush=True)
    r['rows'] = se.start(a.data_dir, os.path.join(a.out, 'tag_ab_node.log'))
    r['load_seconds'] = se.LOAD_SECONDS[-1]
    r['count_seconds'] = dict(se.COUNT_SECONDS)
    print('load %.1f s, first count(*) %s' % (r['load_seconds'], r['count_seconds']), flush=True)
    save()

    node_log = os.path.join(a.out, 'tag_ab_node.log')

    def died(where):
        """A node is gone: keep what it wrote, start the nodes and load again (at most three times). False: no more."""
        nonlocal node_log
        n = len(r.setdefault('deaths', [])) + 1
        print('a node died on %s' % where, flush=True)
        r['deaths'].append({'on': where, 'frames': crash_frames(node_log, a.out, str(n))})
        print(r['deaths'][-1]['frames'][:3000], flush=True)
        save()
        if n > 3:
            r['died_on'] = where
            return False
        node_log = os.path.join(a.out, 'tag_ab_node_%d.log' % (n + 1))
        se.start(a.data_dir, node_log)
        return se.alive()

    # phase 1: plans, first runs, rows
    for q in qids:
        stmt = open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read().strip().rstrip(';')
        d = {'cfg': []}
        r['queries'][q] = d
        rows0 = None
        rows_first = []
        for i, (label, tags) in enumerate(cfgs):
            rc, text, dt, plan = traced_run(stmt, tags, a.timeout)
            if plan is None and rc == 0 and se.alive():
                # (the engine started its log anew during the run: once more for the plan)
                rc2, text2, dt2, plan = traced_run(stmt, tags, a.timeout)
            x = {'first_wall_ms': int(dt * 1000), 'plan': plan, 'ok': rc == 0 and 'rror' not in text[:300],
                 'trace': list(TRACE_LINES)}
            if not x['ok']:
                x['error'] = text[:300].replace('\n', ' ')
            rows = rows_of(text)
            rows_first.append(rows)
            if i == 0:
                rows0 = rows
            x['rows_equal'] = rows == rows0
            if q in ref and isinstance(rows, list):
                ok, msg = c.compare([list(map(str, rr_)) for rr_ in rows], ref[q], ORDER_BY.get(q), Decimal('0.01'))
                x['duckdb'] = 'equal' if ok else msg
                if not ok:
                    x['duckdb_sample'] = [str(rows)[:1500], str(ref[q])[:1500]]
            if not x['rows_equal']:
                x['rows_sample'] = [str(rows)[:1500], str(rows0)[:1500]]
            d['cfg'].append(x)
            print('Q%s %s: first %d ms%s%s%s' % (q, label, x['first_wall_ms'], '' if x['rows_equal'] else ' ROWS DIFFER',
                                             '' if x.get('duckdb', 'equal') == 'equal' else ' NOT AS DUCKDB (%s)' % x['duckdb'],
                                             ' ' + x.get('error', '') if not x['ok'] else ''), flush=True)
            if gone(text):
                x['ok'] = False
                x['died'] = True
                if not died('Q%s %s, first run' % (q, label)):
                    save()
                    se.stop()
                    return 1
                # (once more on the new nodes: this configuration's result, if it runs)
                rc, text, dt, plan = traced_run(stmt, tags, a.timeout)
                rows = rows_of(text)
                rows_first[-1] = rows
                if i == 0:
                    rows0 = rows
                x.update(plan=plan, ok=rc == 0 and 'rror' not in text[:300], rows_equal=rows == rows0, first_wall_ms=int(dt * 1000))
                if q in ref and isinstance(rows, list):
                    ok, msg = c.compare([list(map(str, rr_)) for rr_ in rows], ref[q], ORDER_BY.get(q), Decimal('0.01'))
                    x['duckdb'] = 'equal' if ok else msg
        d['rows_first'] = rows_first
        d['rows_first_kept'] = [r_[:30] if isinstance(r_, list) else r_ for r_ in rows_first]
        shapes = [plan_shape(x['plan']) for x in d['cfg']]
        # (no plan found for one of them: timed as if it differed, not dropped)
        d['differs'] = a.time_all or None in shapes or any(s != shapes[0] for s in shapes[1:])
        print('Q%s: plan %s' % (q, 'differs' if d['differs'] else 'the same'), flush=True)
        save()

    # phase 2: timed runs and stage times of the queries whose plan differs
    for q in qids:
        d = r['queries'][q]
        if not d['differs'] or not all(x['ok'] for x in d['cfg']):
            continue
        stmt = open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read().strip().rstrip(';')
        rows_of_first = d['rows_first']
        runs = [[] for _ in cfgs]
        for _ in range(se.TIMED_RUNS_AB):
            for i, (label, tags) in enumerate(cfgs):
                ph = {}
                ms = se.engine_time(tags + stmt, a.timeout, ph)
                if ms is not None:
                    runs[i].append(ms)
                    d['cfg'][i].setdefault('phases_runs', []).append({k: round(v, 1) for k, v in ph.items() if isinstance(v, (int, float))})
        # once more each, for the rows: the same as the first run of the configuration?
        for i, (label, tags) in enumerate(cfgs):
            rc, text, dt = se.shell(tags + stmt + ';', a.timeout)
            again = rows_of(text)
            d['cfg'][i]['rows_again_equal'] = again == rows_of_first[i]
            if q in ref and isinstance(again, list):
                ok, msg = c.compare([list(map(str, rr_)) for rr_ in again], ref[q], ORDER_BY.get(q), Decimal('0.01'))
                d['cfg'][i]['duckdb_again'] = 'equal' if ok else msg
        for i, (label, tags) in enumerate(cfgs):
            d['cfg'][i]['runs_ms'] = runs[i]
            d['cfg'][i]['best_ms'] = min(runs[i]) if runs[i] else None
            if se.alive():
                d['cfg'][i]['stages'] = stage_times(tags + stmt, a.timeout)
        print('Q%s best: %s' % (q, ', '.join('%s %s ms' % (cfgs[i][0], d['cfg'][i]['best_ms']) for i in range(len(cfgs)))), flush=True)
        save()
        if gone(se.shell('select count(*) from region;', 60)[1]) and not died('Q%s, timed runs' % q):
            break
    # the probe (--probe)
    for q in [x.zfill(2) for x in a.probe.split(',') if x]:
        if not se.alive():
            break
        r.setdefault('probes', []).append(probe.run(q, cfgs, ref, ORDER_BY.get(q), a.timeout, a.out,
                                                 [x.get('plan') for x in r['queries'].get(q, {}).get('cfg', [])]))
        save()
    # repeated runs (--repeat)
    for spec in [x for x in a.repeat.split(',') if x]:
        q, n = spec.split(':')
        q = q.zfill(2)
        stmt = open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read().strip().rstrip(';')
        rep = r.setdefault('repeat', {}).setdefault(q, [[] for _ in cfgs])
        extra = ''.join('%s\n' % t for t in a.repeat_tags.split(',') if t)
        for k in range(int(n)):
            for i, (label, tags) in enumerate(cfgs):
                if not se.alive():
                    break
                rc, text, dt, st, lines = run_with_stages(stmt, a.timeout, tags + extra, 'join filter|hash join')
                rows = rows_of(text)
                res = {'ms': int(dt * 1000), 'stage_rows': {k_: v[1] for k_, v in st.items()}}
                if q in ref and isinstance(rows, list):
                    ok, msg = c.compare([list(map(str, rr_)) for rr_ in rows], ref[q], ORDER_BY.get(q), Decimal('0.01'))
                    res['duckdb'] = 'equal' if ok else msg
                modes = {}
                for l in lines:
                    m = re.search(r'hash join: .*: (\w+)\s*$', l) or re.search(r'hash join: (scan) of', l)
                    if m:
                        modes[m.group(1)] = modes.get(m.group(1), 0) + 1
                res['hash_join_modes'] = modes
                res['join_filter_lines'] = sorted(set(re.sub(r'^\[[^]]*\] ?', '', l) for l in lines if 'join filter' in l))[:8]
                rep[i].append(res)
                print('Q%s %s repeat %d: %d ms, %s, modes %s, %s' % (q, label, k + 1, res['ms'], res.get('duckdb', '-'),
                                                                   modes, res['stage_rows']), flush=True)
                save()
    se.stop()
    r['seconds'] = round(time.time() - t0)
    save()
    print('done in %d s' % r['seconds'], flush=True)
    return 3 if r.get('deaths') else 0


if __name__ == '__main__':
    sys.exit(main())

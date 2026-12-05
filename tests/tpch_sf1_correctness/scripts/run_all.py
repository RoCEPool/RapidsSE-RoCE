#!/usr/bin/env python3
"""The whole test with one command.

  run_all.py [--data-dir DIR] [--rounds N] [--reference duckdb|official] [--timeout SECONDS]

1. checks (or generates) the SF1 data set          prepare_sf1.py
2. produces the reference results                  run_reference.py
3. runs the 22 queries on RapidsSE, N rounds       run_rapidsse.py
4. compares every result with the reference        compare_results.py
5. writes reports/<time>_<commit>/ with the matrix (matrix.md, matrix.csv, summary.json) and,
   per round, the results, plans and logs; reports/LATEST.md is a copy of the newest matrix.

The exit status is 0 only when every query passed in every round.
"""
import argparse, csv, json, os, shutil, sys, time
import common as c
import prepare_sf1, run_reference, run_rapidsse, compare_results

COLS = ['parser', 'binder', 'planner', 'optimizer', 'physical_plan', 'runtime', 'result']


def fixes():
    """queries/../fixes.json: which change made which query pass (maintained with the fixes)."""
    p = os.path.join(c.SUITE, 'fixes.json')
    return json.load(open(p)) if os.path.exists(p) else {}


def se_timed_runs():
    import run_rapidsse
    return run_rapidsse.TIMED_RUNS


def load_table(last, src):
    """The load of RapidsSE by table and step (run_rapidsse.load_schema), next to DuckDB's."""
    ld = last.get('load') or {}
    by = ld.get('by_table')
    if not by:
        return []
    duck = src.get('load_by_table_s') or {}
    md = ['', '## Load, by table and step', '',
          'RapidsSE indexes: **%s** (TPCH_SE_LOAD_INDEXES). Every statement of schema.sql in its own client call, '
          'seconds, the client start-up (%.2f s, a trivial statement) taken off each. DuckDB: create and insert '
          'from the same .tbl file, no index.' % (ld['indexes'], ld.get('client_startup_s', 0)), '',
          '| Table | Create table | Create index | Load | compactidx | RapidsSE total | DuckDB | RapidsSE / DuckDB |',
          '|---|---:|---:|---:|---:|---:|---:|---:|']
    rows = list(by.items()) + [('**All**', ld['by_kind'])]
    for t, d in rows:
        dk = sum(duck.values()) if t == '**All**' else duck.get(t)
        md.append('| %s | %.2f | %.2f | %.2f | %.2f | %.2f | %s | %s |' % (
            t, d['create table'], d['create index'], d['load'], d['compactidx'], d['total'],
            '%.2f' % dk if dk is not None else '-', '%.1f' % (d['total'] / dk) if dk else '-'))
    if ld.get('errors'):
        md += ['', '%d load step(s) failed: %s' % (ld['errors'], '; '.join(
            '%s %s: %s' % (r['table'], r['kind'], r['error']) for r in ld['steps'] if r['error'] or r['rc']))]
    return md


def matrix(rounds, info, src, out_dir, duck_ms=None):
    fx = fixes()
    last = rounds[-1]
    rows = []
    for q in c.QIDS:
        d = last['queries'][q]
        statuses = [r['queries'][q]['status'] for r in rounds]
        final = statuses[0] if len(set(statuses)) == 1 else 'UNSTABLE (' + ', '.join(statuses) + ')'
        f = fx.get(q, {})
        rows.append({'query': 'Q' + q, **{k: d.get(k, 'NOT_RUN') for k in COLS},
                     'time_ms': d.get('wall_ms') or '', 'failure_class': '' if final == 'PASS' else d['status'],
                     'failure_reason': '' if final == 'PASS' else (d.get('error') or ''),
                     'source_files': f.get('source_files', ''), 'fix_commit': f.get('fix', ''),
                     'final_status': final})
    with open(os.path.join(out_dir, 'matrix.csv'), 'w', newline='') as fh:
        w = csv.DictWriter(fh, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)
    passed = sum(1 for r in rows if r['final_status'] == 'PASS')
    blockers = [r for r in rows if r['final_status'] != 'PASS']
    md = ['# TPC-H SF%g correctness: %d/22 PASS' % (info.get('scale_factor', 1), passed), '',
          '| | |', '|---|---|',
          '| Commit | `%s` |' % last['commit'],
          '| Run | %s, %d round(s) |' % (rounds[0]['started'], len(rounds)),
          '| Engine | RapidsSE `bin/rapidsse`, %s |' % last['node'],
          ('| Data | TPC-H scale factor 1, %s, checksums pinned in `reference/dataset.json` |' % info['generator']
           if info.get('scale_factor', 1) == 1 else '| Data | TPC-H scale factor %g, %s |' % (info['scale_factor'], info['generator'])),
          '| Load | RapidsSE %s s (create, load and index of all tables); reference %s s |'
          % (last.get('load_seconds', '?'), src.get('load_seconds', '-')),
          '| Reference | %s |' % src['engine'],
          '| Numeric tolerance | %s on decimal columns; everything else exact |' % src['numeric_tolerance'],
          '| Client overhead | about %s ms of every time below is the JDBC client starting |'
          % last.get('client_overhead_ms', '?'), '',
          '| Query | Parser | Binder | Logical plan | Optimizer | Physical plan | Runtime | Result | Time ms | '
          'Failure class | Final status | Fixed by |', '|---|---|---|---|---|---|---|---|---:|---|---|---|']
    for r in rows:
        md.append('| %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | **%s** | %s |' % (
            r['query'], r['parser'], r['binder'], r['planner'], r['optimizer'], r['physical_plan'], r['runtime'],
            r['result'], r['time_ms'], r['failure_class'], r['final_status'], r['fix_commit']))
    md += ['', '## Remaining blockers', '']
    md += ['- **%s** %s: %s' % (r['query'], r['failure_class'], r['failure_reason']) for r in blockers] or ['None.']
    warn = last.get('warnings') or []
    if warn:
        md += ['', '## Known defects seen in this run', ''] + ['- ' + w for w in warn]
    if len(rounds) > 1:
        md += ['', '## Rounds', '', '| Round | PASS | Total time ms |', '|---|---|---:|']
        for i, r in enumerate(rounds, 1):
            md.append('| %d | %d/22 | %d |' % (i, sum(1 for d in r['queries'].values() if d['status'] == 'PASS'),
                                              sum(d.get('wall_ms') or 0 for d in r['queries'].values())))
    if duck_ms:
        over = last.get('client_overhead_ms') or 0
        md += ['', '## Time against DuckDB on the same machine', '',
               'RapidsSE: time in the engine, best of %d runs of the last round, from the start of the SQL '
               'compiler to the end of the job (the /phaseTimes marks; the JDBC client and the printing of '
               'the rows are left out); the compiled code comes from the cache. Wall: one run as the JDBC '
               'client sees it, minus the client overhead (%d ms). %s: best of three executions in '
               'process, %d threads. %s' % (se_timed_runs(), over, src.get('engine_times') or src['engine'], os.cpu_count(),
                                             os.environ.get('TPCH_BUILD_NOTE', '')), '',
               '| Query | RapidsSE ms | Wall ms | DuckDB ms | RapidsSE / DuckDB |', '|---|---:|---:|---:|---:|']
        tot_r = tot_d = 0
        for r in rows:
            q = r['query'][1:]
            eng = last['queries'][q].get('engine_ms')
            if not r['time_ms'] or q not in duck_ms:
                continue
            wall = max(int(r['time_ms']) - over, 1)
            net = eng if eng else wall
            tot_r += net
            tot_d += duck_ms[q]
            md.append('| %s | %d | %d | %.0f | %.1f |' % (r['query'], net, wall, duck_ms[q], net / max(duck_ms[q], 0.1)))
        if tot_d:
            md.append('| **Total** | **%d** | | **%.0f** | **%.1f** |' % (tot_r, tot_d, tot_r / tot_d))
        # where the RapidsSE time goes, and what the first run after the load costs on both sides
        duck_first = dict(run_reference.FIRST_MS)
        md += ['', '## RapidsSE phases and first runs', '',
               'Phases of the best RapidsSE run, ms: SQL compiler, run-time optimiser, C compile (0 when the code '
               'comes from the cache), execution, the rest of the job. First: the engine time of the first '
               'timed run, which follows one earlier run of the query (that one decodes the columns it reads '
               'into the column cache; its time as the client sees it is in the Wall column above). DuckDB first: '
               'its first execution after its load.', '',
               '| Query | SQL | Optimise | C compile | Execute | Other | First | Runs | DuckDB first |',
               '|---|---:|---:|---:|---:|---:|---:|---|---:|']
        for r in rows:
            q = r['query'][1:]
            d = last['queries'][q]
            ph = d.get('phases_ms') or {}
            if not ph:
                continue
            runs = d.get('engine_runs_ms') or []
            md.append('| %s | %.0f | %.0f | %.0f | %.0f | %.0f | %s | %s | %s |' % (
                r['query'], ph.get('sql', 0), ph.get('optimise', 0) + ph.get('weave', 0), ph.get('ccompile', 0),
                ph.get('execute', 0), ph.get('other', 0), runs[0] if runs else '', ' '.join(str(x) for x in runs),
                ('%.0f' % duck_first[q]) if q in duck_first else ''))
        counts = last.get('count_seconds') or {}
        if counts:
            md += ['', 'First statement on each table after the load (count(*)), s: ' +
                   ', '.join('%s %.1f' % kv for kv in counts.items()) + '.']
    md += load_table(last, src)
    md += ['', 'Stage columns: Parser, Binder and Logical plan come from `EXPLAIN` (SQL compiler); Optimizer and '
           'Physical plan from the optimised pipeline of the run-time optimiser; Runtime from the execution; '
           'Result from the comparison with the reference. Plans, logs and rows of every query are next to '
           'this file.', '']
    c.write(os.path.join(out_dir, 'matrix.md'), '\n'.join(md))
    c.write(os.path.join(out_dir, 'summary.json'), json.dumps(
        {'commit': last['commit'], 'passed': passed, 'total': 22, 'rounds': len(rounds),
         'reference': src['engine'], 'blockers': [r['query'] for r in blockers],
         'status': {r['query']: r['final_status'] for r in rows},
         'time_ms': {r['query']: r['time_ms'] for r in rows},
         'engine_ms': {'Q' + q: d.get('engine_ms') for q, d in last['queries'].items()},
         'client_overhead_ms': last.get('client_overhead_ms'), 'duckdb_ms': duck_ms or {},
         'duckdb_first_ms': dict(run_reference.FIRST_MS),
         'phases_ms': {'Q' + q: d.get('phases_ms') for q, d in last['queries'].items()},
         'engine_runs_ms': {'Q' + q: d.get('engine_runs_ms') for q, d in last['queries'].items()},
         'load_seconds': last.get('load_seconds'), 'count_seconds': last.get('count_seconds'),
         'load': {k: v for k, v in (last.get('load') or {}).items() if k != 'steps'},
         'duckdb_load_by_table_s': src.get('load_by_table_s') or {}}, indent=2) + '\n')
    return passed


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--data-dir', default=c.DATA)
    ap.add_argument('--rounds', type=int, default=1)
    ap.add_argument('--reference', choices=['duckdb', 'official'])
    ap.add_argument('--timeout', type=int, default=1200)
    a = ap.parse_args()

    print('1. data set')
    if c.SCALE != 1:
        if any(not os.path.exists(os.path.join(a.data_dir, t + '.tbl')) for t in c.SF1_ROWS):
            sys.exit('the SF%g data set in %s is incomplete: nothing was run' % (c.SCALE, a.data_dir))
        info = {'scale_factor': c.SCALE, 'generator': 'dbgen (dbgen/ of this repository)'}
    else:
        ok, info = prepare_sf1.check(a.data_dir)
        if not ok:
            sys.exit('the data set is not a complete SF1 data set: nothing was run')
    print('2. reference results')
    src = run_reference.run(a.reference, a.data_dir)
    print('   ' + src['engine'])
    out_dir = os.path.join(c.REPORTS, '%s_%s' % (time.strftime('%Y%m%d-%H%M%S'), c.git_commit()[:10]))  # the directory name: the commit only
    rounds = []
    for i in range(1, a.rounds + 1):
        print('3. RapidsSE, round %d of %d' % (i, a.rounds))
        rd = os.path.join(out_dir, 'round%d' % i)
        run_rapidsse.run(rd, a.data_dir, None, a.timeout)
        rounds.append(compare_results.compare_run(rd))
        # the status after every round, so that an interrupted run still leaves its evidence
        passed = matrix(rounds, info, src, out_dir, dict(run_reference.TIMES_MS))
        print('   round %d: %d/22 PASS' % (i, passed))
    c.write(os.path.join(out_dir, 'dataset.json'), json.dumps(info, indent=2) + '\n')
    shutil.copy(os.path.join(out_dir, 'matrix.md'), os.path.join(c.REPORTS, 'LATEST.md'))
    shutil.copy(os.path.join(out_dir, 'summary.json'), os.path.join(c.REPORTS, 'LATEST.json'))
    print('report: ' + os.path.relpath(out_dir, c.REPO))
    sys.exit(0 if passed == 22 else 1)


if __name__ == '__main__':
    main()

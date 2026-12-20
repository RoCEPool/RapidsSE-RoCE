#!/usr/bin/env python3
"""RapidsSE against DuckDB stage by stage, on one machine.

Reads the output of aws/tiers.py (RapidsSE's stages of every query: the operators of each stage,
their work summed over the partitions, rows, start and end) and DuckDB's EXPLAIN ANALYZE of the
same queries on the same machine (reference/duckdb_profile/qNN.txt: every operator's time summed
over its threads, and rows). Both sides are put into the same kinds of work:

  scan       reading a table (DuckDB TABLE_SCAN; a RapidsSE stage that scans and joins nothing)
  join       DuckDB's joins; a RapidsSE stage that joins (index or hash join)
  aggregate  GROUP BY and aggregates (a RapidsSE stage whose heaviest operator groups)
  other      projections, filters, sorts, top-n, the rest

and for every query and config it writes, per kind, DuckDB's CPU ms against RapidsSE's work ms,
the rows each produced, and RapidsSE's time outside its stages (planning, the C compile, waiting
for the first rows, the last stage to the result). The largest differences, over all queries,
come first.

  stage_compare.py --tiers OUT/tiers.json --profiles reference/duckdb_profile --out OUT/STAGES.md
"""
import argparse
import json
import os
import re

KINDS = ['scan', 'join', 'aggregate', 'other']


def _ms(t):
    m = re.match(r'([\d.]+)\s*(s|ms|µs|us)$', t.strip())
    if not m:
        return 0.0
    v = float(m.group(1))
    return v * {'s': 1000.0, 'ms': 1.0, 'µs': 0.001, 'us': 0.001}[m.group(2)]


def duck_operators(text):
    """[(name, rows, ms)] of the operator boxes of an EXPLAIN ANALYZE text (boxes may stand side
    by side: each is followed down its own left edge)."""
    lines = text.split('\n')
    ops = []
    for r, line in enumerate(lines):
        for m in re.finditer('╭─ ([^─]+?) ─', line):
            c = m.start()
            name = m.group(1).strip()
            if name == 'Summary':
                continue
            content = []
            for l in lines[r + 1:]:
                if c >= len(l) or l[c] != '│':
                    break
                end = l.find('│', c + 1)
                content.append(l[c + 1:end if end > 0 else len(l)].strip())
            rows, ms = None, 0.0
            for cl in reversed(content):
                mm = re.match(r'([\d,]+) rows\s+(\S+)$', cl)
                if mm:
                    rows, ms = int(mm.group(1).replace(',', '')), _ms(mm.group(2))
                    break
            ops.append((name, rows, ms))
    return ops


def duck_operators_json(prof):
    """[(name, rows, ms)] of DuckDB's JSON profile (PRAGMA enable_profiling='json'), every
    operator of the tree; the key names differ between DuckDB versions."""
    ops = []

    def walk(n):
        name = n.get('operator_name') or n.get('name') or n.get('operator_type')
        t = n.get('operator_timing', n.get('timing'))
        rows = n.get('operator_cardinality', n.get('cardinality', n.get('intermediate_rows')))
        if name and t is not None and name.strip().upper() not in ('QUERY', 'RESULT_COLLECTOR', 'EXPLAIN_ANALYZE'):
            ops.append((name.strip().replace('_', ' ').title(), rows, float(t) * 1000.0))
        for ch in n.get('children', []) + n.get('operator', []):    # the root: {"operator": [...]}
            walk(ch)
    walk(prof)
    return ops


def duck_kind(name):
    n = name.upper().replace(' ', '_')
    if 'SCAN' in n:
        return 'scan'
    if 'JOIN' in n or 'CROSS_PRODUCT' in n:
        return 'join'
    if 'GROUP_BY' in n or 'AGGREGATE' in n:
        return 'aggregate'
    return 'other'


def se_kind(ops):
    """The kind of a RapidsSE stage from its operators (pipeline text, e.g. 'IndexJoin orders')."""
    names = [o.split()[0].lower() for o in ops if o.split()]
    if any(n in ('indexjoin', 'hashjoin', 'crossjoin', 'keyexists', 'keynotexists') for n in names):
        return 'join'
    if any(n in ('gbyagg', 'ordagg', 'aggreg', 'aggregate') for n in names):
        return 'aggregate'
    if any(n in ('scan', 'indexscan', 'inflate') for n in names):
        return 'scan'
    return 'other'


def compare(tiers, profiles):
    duck_ms = tiers.get('duckdb_ms', {})
    out = {}
    for cfg, res in tiers['configs'].items():
        for q, r in res['queries'].items():
            d = out.setdefault(q, {'duckdb_ms': duck_ms.get(q), 'duck': {k: [0.0, 0] for k in KINDS},
                                   'duck_ops': [], 'se': {}})
            pf = os.path.join(profiles, 'q%s.txt' % q)
            pj = os.path.join(profiles, 'q%s.json' % q)
            if not d['duck_ops'] and os.path.exists(pj):
                try:
                    ops_j = duck_operators_json(json.load(open(pj)))
                    if sum(ms for _, _, ms in ops_j) > 0:      # a profile without operator times: the text
                        d['duck_ops'] = ops_j
                except ValueError:
                    pass
            if os.path.exists(pf) and not d['duck_ops']:
                d['duck_ops'] = duck_operators(open(pf).read())
                for name, rows, ms in d['duck_ops']:
                    k = duck_kind(name)
                    d['duck'][k][0] += ms
                    d['duck'][k][1] = max(d['duck'][k][1], rows or 0)
            st = r.get('stages') or {}
            ops = r.get('stage_ops') or {}
            kinds = {k: [0.0, 0] for k in KINDS}
            detail = []
            for s, v in sorted(st.items()):
                k = se_kind(ops.get(s, []))
                kinds[k][0] += v[0]
                kinds[k][1] = max(kinds[k][1], v[1])
                detail.append({'stage': s, 'kind': k, 'ops': ops.get(s, []), 'work_ms': v[0], 'rows': v[1],
                               'max_ptn_ms': v[2], 'start_ms': v[3], 'end_ms': v[4]})
            span = max((v[4] for v in st.values() if v[4] is not None), default=0.0)
            d['se'][cfg] = {'best_ms': r.get('best_ms'), 'kinds': kinds, 'stages': detail,
                            'stage_span_ms': span, 'phases_ms': r.get('phases_ms') or {},
                            'outside_stages_ms': (r.get('best_ms') or 0) - span}
    return out


def report(cmp, cfgs, path):
    md = ['## RapidsSE against DuckDB, stage by stage, one machine', '',
          'DuckDB: EXPLAIN ANALYZE, every operator\'s time summed over its threads (CPU ms). RapidsSE: '
          'every stage\'s work summed over the partitions (ms). Both sorted into the same kinds of work. '
          '"Outside" = RapidsSE\'s engine time (best run, the JDBC client left out) not covered by its stages.', '']
    # the totals per kind
    for cfg in cfgs:
        tot_d = {k: 0.0 for k in KINDS}
        tot_s = {k: 0.0 for k in KINDS}
        out_s = 0.0
        best = duck = 0.0
        for q, d in cmp.items():
            s = d['se'].get(cfg)
            if not s or s['best_ms'] is None:
                continue
            for k in KINDS:
                tot_d[k] += d['duck'][k][0]
                tot_s[k] += s['kinds'][k][0]
            out_s += max(s['outside_stages_ms'], 0)
            best += s['best_ms']
            duck += d['duckdb_ms'] or 0
        md += ['### %s: all queries' % cfg, '',
               '| | DuckDB | RapidsSE | difference | RapidsSE / DuckDB |', '|---|---:|---:|---:|---:|',
               '| elapsed ms (sum of the queries) | %.0f | %.0f | %+.0f | %s |' % (
                   duck, best, best - duck, '%.2f' % (best / duck) if duck else '-')]
        for k in sorted(KINDS, key=lambda k: -(tot_s[k] - tot_d[k])):
            md.append('| %s, CPU/work ms | %.0f | %.0f | %+.0f | %s |' % (
                k, tot_d[k], tot_s[k], tot_s[k] - tot_d[k], '%.2f' % (tot_s[k] / tot_d[k]) if tot_d[k] else '-'))
        md += ['| RapidsSE outside its stages, ms | | %.0f | | |' % out_s, '']
        # per query: the kind with the largest difference
        rows = []
        for q, d in sorted(cmp.items()):
            s = d['se'].get(cfg)
            if not s or s['best_ms'] is None:
                continue
            diffs = {k: s['kinds'][k][0] - d['duck'][k][0] for k in KINDS}
            kmax = max(diffs, key=lambda k: diffs[k])
            rows.append((s['best_ms'] - (d['duckdb_ms'] or 0), q, d, s, kmax, diffs))
        md += ['| Query | DuckDB ms | RapidsSE ms | gap | outside stages | largest difference | '
               + ' | '.join('%s D/R' % k for k in KINDS) + ' |', '|---|' + '---:|' * (5 + len(KINDS))]
        for gap, q, d, s, kmax, diffs in sorted(rows, key=lambda x: -x[0]):
            md.append('| Q%s | %s | %.0f | %+.0f | %.0f | %s %+.0f | ' % (
                q, '%.0f' % d['duckdb_ms'] if d['duckdb_ms'] else '-', s['best_ms'], gap,
                s['outside_stages_ms'], kmax, diffs[kmax])
                + ' | '.join('%.0f/%.0f' % (d['duck'][k][0], s['kinds'][k][0]) for k in KINDS) + ' |')
        md.append('')
    # every stage and every DuckDB operator of every query
    md += ['### Detail: RapidsSE stages and DuckDB operators of each query', '']
    for q, d in sorted(cmp.items()):
        md += ['#### Q%s' % q, '']
        if d['duck_ops']:
            md.append('DuckDB: ' + '; '.join('%s %s rows %.0f ms' % (n, '-' if r is None else '{:,}'.format(r), ms)
                                             for n, r, ms in d['duck_ops'] if ms >= 1 or (r or 0) > 0))
            md.append('')
        for cfg in cfgs:
            s = d['se'].get(cfg)
            if not s:
                continue
            md += ['%s (best %s ms, stages end at %.0f ms):' % (cfg, s['best_ms'], s['stage_span_ms']), '',
                   '| stage | kind | operators | work ms | rows | most of one partition ms | start | end |',
                   '|---|---|---|---:|---:|---:|---:|---:|']
            for x in s['stages']:
                md.append('| %s | %s | %s | %.1f | %s | %.1f | %s | %s |' % (
                    x['stage'], x['kind'], ', '.join(x['ops'])[:120], x['work_ms'], '{:,}'.format(x['rows']),
                    x['max_ptn_ms'], x['start_ms'], x['end_ms']))
            md.append('')
    open(path, 'w').write('\n'.join(md) + '\n')
    return md


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--tiers', required=True)
    ap.add_argument('--profiles', required=True)
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    tiers = json.load(open(a.tiers))
    cmp = compare(tiers, a.profiles)
    json.dump(cmp, open(os.path.splitext(a.out)[0] + '.json', 'w'), indent=1)
    md = report(cmp, list(tiers['configs']), a.out)
    print('\n'.join(md))


if __name__ == '__main__':
    main()

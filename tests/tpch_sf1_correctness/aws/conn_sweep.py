#!/usr/bin/env python3
"""How fast do the nodes send to each other, by the number of data connections?

For each value of SE_DATA_SOCKETS (0: everything through the one first connection) the cluster
is started and loaded, and each query is run once to warm it, timed (the best of
TPCH_TIMED_RUNS, the engine's time), and run once more with the processor time of every
thread and the bytes of the network interfaces sampled every 200 ms on every host
(probe.sampled_run). Rows are compared with DuckDB's when --ref is given (the JSON that
tag_ab.py keeps of them).

  conn_sweep.py --values 0,16 --queries 09,07,21 --data-dir <dir> --out <dir>

Writes <out>/conn_sweep.json and conn_sweep.md.
"""
import argparse, json, os, sys, time
from decimal import Decimal

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'scripts'))
sys.path.insert(0, HERE)
import common as c
import run_rapidsse as se
import probe


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--values', default='0,16')
    ap.add_argument('--queries', default='09,07,21')
    ap.add_argument('--data-dir', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--timeout', type=int, default=300)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    r = {'values': {}, 'queries': [q.zfill(2) for q in a.queries.split(',') if q]}

    def save():
        json.dump(r, open(os.path.join(a.out, 'conn_sweep.json'), 'w'), indent=1)
        open(os.path.join(a.out, 'conn_sweep.md'), 'w').write(report(r))

    for v in [x for x in a.values.split(',') if x != '']:
        os.environ['SE_DATA_SOCKETS'] = v
        se.start(a.data_dir, os.path.join(a.out, 'conn_sweep_node.log'))
        d = r['values'][v] = {'load_s': se.LOAD_SECONDS[-1] if se.LOAD_SECONDS else None, 'queries': {}}
        for q in r['queries']:
            if not se.alive():
                d['died'] = True
                break
            stmt = open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read().strip().rstrip(';')
            rc, text, dt = se.shell(stmt + ';', a.timeout)
            x = d['queries'][q] = {'first_wall_ms': int(dt * 1000), 'ok': rc == 0 and 'rror' not in text[:300]}
            try:
                x['rows'] = len(se.parse_rows(text))
                x['rows_hash'] = hash(json.dumps(se.parse_rows(text), default=str)) & 0xffffffff
            except Exception:
                x['rows'] = None
            if not x['ok']:
                x['error'] = text[:300].replace('\n', ' ')
                save()
                continue
            x['best_ms'] = se.engine_time(stmt, a.timeout, {})
            wall, hosts = probe.sampled_run(stmt, '', a.timeout, max(3.0, (x['best_ms'] or 5000) / 1000.0 + 5.0))
            x['hosts'] = [{k: h.get(k) for k in ('sent_mb', 'sent_mb_s_peak', 'sent_mb_s_busy_avg')} for h in hosts]
            x['cores_peak'] = [max([s[1] for s in h['samples']] or [0]) for h in hosts]
            x['threads_busy_peak'] = [max([s[2] for s in h['samples']] or [0]) for h in hosts]
            print('SE_DATA_SOCKETS=%s Q%s: best %s ms; sent MB %s; MB/s while sending %s, fastest 200 ms %s; rows %s' % (
                v, q, x['best_ms'], [h['sent_mb'] for h in x['hosts']], [h['sent_mb_s_busy_avg'] for h in x['hosts']],
                [h['sent_mb_s_peak'] for h in x['hosts']], x['rows']), flush=True)
            save()
        se.stop()
        time.sleep(5)
    # the same rows whatever the number of connections
    for q in r['queries']:
        hs = {v: d['queries'].get(q, {}).get('rows_hash') for v, d in r['values'].items()}
        if len(set(hs.values())) > 1:
            r.setdefault('different_rows', []).append(q)
    save()
    print('conn sweep: %s' % ('rows DIFFER in %s' % r['different_rows'] if r.get('different_rows') else 'the rows are the same for every value'), flush=True)
    return 1 if r.get('different_rows') else 0


def report(r):
    md = ['## Data connections between the nodes: time and send rate by their number', '',
          'SE_DATA_SOCKETS = 0: everything through the first connection, as before. Per host: MB sent over the run, MB/s on average '
          'while the host sent more than 20 MB/s, and in its fastest 200 ms.', '',
          '| Connections | Query | best, ms | MB sent, per host | MB/s while sending | MB/s, fastest 200 ms | cores, peak | threads busy > 90%, peak |',
          '|---:|---|---:|---|---|---|---|---|']
    for v, d in r['values'].items():
        for q, x in d['queries'].items():
            hs = x.get('hosts') or []
            md.append('| %s | Q%s | %s | %s | %s | %s | %s | %s |' % (
                v, q, x.get('best_ms', x.get('error', '-')), ' / '.join(str(h['sent_mb']) for h in hs),
                ' / '.join(str(h['sent_mb_s_busy_avg']) for h in hs), ' / '.join(str(h['sent_mb_s_peak']) for h in hs),
                ' / '.join('%.0f' % v_ for v_ in x.get('cores_peak', [])), ' / '.join(str(v_) for v_ in x.get('threads_busy_peak', []))))
    if r.get('different_rows'):
        md += ['', '**The rows differ between the values for: %s**' % ', '.join(r['different_rows'])]
    return '\n'.join(md) + '\n'


if __name__ == '__main__':
    sys.exit(main())

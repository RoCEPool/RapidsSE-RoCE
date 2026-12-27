#!/usr/bin/env python3
"""Two nodes: TPC-H Q11 with its sub-query kept as a first pass (job tag /having_two_pass).

On a grid of 16 partitions or more with many groups the HAVING of Q11 against the sum over
all the groups keeps its sub-query, and the GROUP BY and the HAVING of the second pass run in
the partitions (doc/design/having-two-pass.md). CI has fewer partitions, so the rule keeps the
groups in memory at the origin there; this asks for the two passes with the tag and checks

  1. the rows are those of the default plan (which run_all.py compares with DuckDB), also
     with /optimiser_off_gbyagg_there (a hash cast in front of the GROUP BY) and with
     /optimiser_off_scalar_gbyagg (the GROUP BY keeps its node and origin merges);
  2. with the tag the optimiser says that the rows of the GROUP BY are in the partition of
     their key, and the plan has no stage "on all nodes" behind the second pass.
"""
import os, re, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import common as c
import run_rapidsse as se


def run(tags, stmt):
    # the file stays open: a log of 20 MB is renamed and a new one begun, and
    # the plan of this statement may be in either
    with open(se.ENGINE_LOG, errors='replace') as f:
        f.seek(0, os.SEEK_END)
        rc, text, dt = se.shell('/optimiser_trace %s\n%s;' % (tags, stmt), 300)
        time.sleep(0.5)
        log = f.read()
        if os.fstat(f.fileno()).st_ino != os.stat(se.ENGINE_LOG).st_ino:
            with open(se.ENGINE_LOG, errors='replace') as f2:
                log += f2.read()
    log = re.sub(r'\[20\d\d-\d\d-\d\d \d\d:\d\d:\d\d\] ', '', log)
    try:
        rows = se.parse_rows(text)
    except Exception:
        rows = None
    return rows, log


def main():
    se.start(c.DATA, os.path.join(c.REPORTS, 'having_two_pass_node.log'))
    stmt = open(os.path.join(c.QUERIES, 'q11.sql')).read().strip().rstrip(';')
    bad = []
    ref, _ = run('', stmt)
    if not ref:
        bad.append('the default plan gave no rows')
    for tags in ('/having_two_pass', '/having_two_pass /optimiser_off_gbyagg_there',
                 '/having_two_pass /optimiser_off_scalar_gbyagg', '/optimiser_off_having_two_pass'):
        rows, log = run(tags, stmt)
        same = rows == ref
        print('%-52s rows %s, as the default plan: %s' % (tags, len(rows) if rows else rows, same))
        if not same:
            bad.append('%s: other rows' % tags)
        if tags == '/having_two_pass':
            if 'its rows are in the partition of key' not in log:
                bad.append('with /having_two_pass the GROUP BY was not made local')
            a = log.rfind('Optimised pipeline:')
            plan = log[a:log.find('End of optimised pipeline', a)] if a >= 0 else ''
            stages = re.findall(r'stage (S\d\d) on ([a-z ]+?) *:', plan)
            nodes = [s for s, topo in stages if topo == 'all nodes']
            print('  stages: %d, on all nodes: %s' % (len(stages), nodes))
            # one node level only: the sum of the sub-query
            if plan and len(nodes) > 1:
                bad.append('with /having_two_pass the second pass still merges on the nodes: %s' % nodes)
    se.stop()
    if bad:
        print('FAILED: ' + '; '.join(bad))
        return 1
    print('PASSED')
    return 0


if __name__ == '__main__':
    sys.exit(main())

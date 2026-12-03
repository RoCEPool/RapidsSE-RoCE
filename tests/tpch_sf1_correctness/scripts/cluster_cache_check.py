#!/usr/bin/env python3
"""The statement and plan caches on a cluster: a change made through another node must be seen.

  TPCH_SE_NODES=2 cluster_cache_check.py

A SELECT is compiled and optimised once and its plan kept (Steps_SqlCompiler.cpp); an entry is
only as good as the catalogue and the data it was compiled at. On a cluster the change can come
through another node. This runs a statement through node 1 (so that it is cached), changes the
table through node 2 (other columns, other rows, dropped), and runs the same text through node 1
again: every answer must be that of the table as it is now. Exit status 0 when all are.
"""
import os, sys, tempfile
import run_rapidsse as se

T = 'cache_chk'


def rows(out):
    return [l.strip() for l in out.splitlines() if l.strip() and not l.startswith('"')]


def main():
    if se.NODES < 2:
        sys.exit('set TPCH_SE_NODES=2 (or more)')
    d = tempfile.mkdtemp()
    f1, f2 = os.path.join(d, 'a.tbl'), os.path.join(d, 'b.tbl')
    open(f1, 'w').write(''.join('%d|%d|\n' % (i, i * 10) for i in range(1, 101)))
    open(f2, 'w').write(''.join('%d|v%03d|\n' % (i, i) for i in range(1, 41)))
    se.start_nodes(os.path.join(d, 'node.log'))
    last = se.NODES - 1
    bad = []

    def check(what, sql, node, want):
        got = rows(se.shell(sql, 120, node)[1])
        ok = want(got)
        print('  %-58s %s  %s' % (what, 'ok' if ok else 'WRONG', got[:3]), flush=True)
        if not ok:
            bad.append(what)

    q = 'select count(*), max(b) from %s;' % T
    se.shell('create table %s (a integer not null, b integer);\nload %s "%s" <field_delimiter> = "|";' % (T, T, f1), 120, 0)
    for i in (1, 2):   # the second run is the cached one
        check('node 1, run %d: 100 rows, max 1000' % i, q, 0, lambda g: g == ['100,1000'])
    # other columns, made through the last node
    se.shell('drop table %s;\ncreate table %s (a integer not null, b varchar(10));\nload %s "%s" <field_delimiter> = "|";'
             % (T, T, T, f2), 120, last)
    check('node 1 after node %d remade the table: 40 rows, max v040' % (last + 1), q, 0,
          lambda g: len(g) == 1 and g[0].startswith('40,') and 'v040' in g[0])
    # more rows through the last node
    se.shell('load %s "%s" <field_delimiter> = "|";' % (T, f2), 120, last)
    check('node 1 after node %d loaded 40 more rows: 80' % (last + 1), q, 0, lambda g: len(g) == 1 and g[0].startswith('80,'))
    # dropped through the last node: an error, not the rows of the cached plan
    se.shell('drop table %s;' % T, 120, last)
    out = se.shell(q, 120, 0)[1]
    ok = 'rror' in out
    print('  %-58s %s  %s' % ('node 1 after node %d dropped the table: an error' % (last + 1), 'ok' if ok else 'WRONG', out[:80].replace('\n', ' ')))
    if not ok:
        bad.append('dropped table')
    se.stop()
    print('cluster cache check: %s' % ('PASS' if not bad else 'FAIL: ' + '; '.join(bad)))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
"""Step 5 of the test: compare the rows of a run with the reference results.

  compare_results.py RUN_DIR

Sets the final status of every query in RUN_DIR/run.json and returns the number that passed.
The rules are in README.md ("How results are compared").
"""
import json, os, sys
from decimal import Decimal
import common as c


def write_diff(run_dir, q, got, want, tol):
    """A result that differs from the reference leaves both sides in the report: diffs/qNN.txt with
    the rows that have no partner on the other side (the first 40 of each) and expected/qNN.csv, the
    reference itself. The report is what is brought back from a machine that is then gone, and the
    one line "row n is not in the reference" was all there was of Q22 at SF100."""
    used, only_got = set(), []
    for g in got:
        k = next((i for i, w in enumerate(want) if i not in used and len(w) == len(g) and c.same_row(g, w, tol)), None)
        if k is None:
            only_got.append(g)
        else:
            used.add(k)
    only_want = [w for i, w in enumerate(want) if i not in used]
    lines = ['Q%s: %d rows, reference %d rows; %d without a partner in the reference, %d of the reference without one'
             % (q, len(got), len(want), len(only_got), len(only_want)), '', 'only in the result:']
    lines += ['  ' + ' | '.join(str(x) for x in r) for r in only_got[:40]]
    lines += ['', 'only in the reference:']
    lines += ['  ' + ' | '.join(str(x) for x in r) for r in only_want[:40]]
    rel = os.path.join('diffs', 'q%s.txt' % q)
    c.write(os.path.join(run_dir, rel), '\n'.join(lines) + '\n')
    src = os.path.join(c.EXPECTED, 'q%s.csv' % q)
    if os.path.exists(src) and os.path.getsize(src) < 5000000:
        c.write(os.path.join(run_dir, 'expected', 'q%s.csv' % q), open(src).read())
    return rel


def compare_run(run_dir):
    res = json.load(open(os.path.join(run_dir, 'run.json')))
    src = json.load(open(os.path.join(c.EXPECTED, 'source.json')))
    tol = Decimal(src['numeric_tolerance']) if src.get('numeric_tolerance') else None
    order_by = json.load(open(os.path.join(c.QUERIES, 'order_by.json')))
    res['reference'] = src['engine']
    for q, d in res['queries'].items():
        d['result'] = 'NOT_RUN'
        if d['class'] != 'EXECUTED':
            d['status'] = d['class']
            continue
        got = c.load_rows(os.path.join(run_dir, 'results', 'q%s.csv' % q))
        want = c.load_rows(os.path.join(c.EXPECTED, 'q%s.csv' % q))
        ok, msg = c.compare(got, want, order_by.get(q), tol)
        d['result'] = 'PASS' if ok else 'FAIL'
        d['comparison'] = msg
        d['status'] = 'PASS' if ok else 'WRONG_RESULT'
        if not ok:
            d['error'] = msg
            d['diff'] = write_diff(run_dir, q, got, want, tol)
    c.write(os.path.join(run_dir, 'run.json'), json.dumps(res, indent=2) + '\n')
    return res


if __name__ == '__main__':
    r = compare_run(sys.argv[1])
    n = sum(1 for d in r['queries'].values() if d['status'] == 'PASS')
    print('%d/%d PASS' % (n, len(r['queries'])))

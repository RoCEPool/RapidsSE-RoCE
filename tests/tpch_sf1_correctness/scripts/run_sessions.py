#!/usr/bin/env python3
"""More sessions than engine threads: every statement must end, with the rows of one session.

A job that forks a child job (every statement does) waits for the child in the operating system,
and its general thread with it. With as many statements at that point as the node has general
threads there was no thread left to run a child, and the node stood still: two sessions on two
threads stalled about every third run. The scheduler now spawns a spare general thread for each
thread that waits (Scheduler::vThread_BlockingBegin). This run fails if a session does not end
in time or returns other rows than a single session did.

  TPCH_SE_THREADS=2 run_sessions.py --data-dir DIR [--sessions 2,4,8] [--queries 01,06] [--repeat 3]

Prints the statements per second of each number of sessions (one session = 1.00), the start of
the clients included: a guide only, the run is a test that every session ends.
"""
import argparse
import hashlib
import os
import re
import sys
import tempfile
import threading
import time

import common as c
import run_rapidsse as se


def rows_of(out):
    """The rows as text, numbers to two decimals (a DECIMAL sum past 16 digits may differ in its
    last digit from run to run)."""
    return hashlib.md5(re.sub(r'-?\d+\.\d+', lambda m: '%.2f' % float(m.group(0)), out).encode()).hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--data-dir', required=True)
    ap.add_argument('--sessions', default='1,2,4,8')
    ap.add_argument('--queries', default='01,06')
    ap.add_argument('--repeat', type=int, default=10, help='statements of a session')
    ap.add_argument('--timeout', type=int, default=240, help='seconds for one number of sessions')
    a = ap.parse_args()

    se.start(a.data_dir, os.path.join(tempfile.mkdtemp(prefix='se_sessions_'), 'node.log'))
    bad = []
    try:
        for q in a.queries.split(','):
            stmt = open('%s/q%s.sql' % (c.QUERIES, q)).read().strip().rstrip(';')
            script = ';\n'.join([stmt] * a.repeat) + ';'
            rc, out, dt = se.shell(script, a.timeout)          # compiled, caches built; the rows to expect
            if rc or se.error_of(out):
                bad.append('Q%s, one session: %s' % (q, se.error_of(out) or rc))
                continue
            want = rows_of(out)
            base = None
            for n in [int(x) for x in a.sessions.split(',')]:
                got = []

                def run():
                    try:
                        rc, out, dt = se.shell(script, a.timeout)
                        got.append('error: %s' % (se.error_of(out) or rc) if rc or se.error_of(out)
                                   else rows_of(out))
                    except Exception as e:                      # the client's timeout: a stall
                        got.append('no end within %d s (%s)' % (a.timeout, type(e).__name__))
                ts = [threading.Thread(target=run) for _ in range(n)]
                t0 = time.time()
                for t in ts:
                    t.start()
                for t in ts:
                    t.join()
                wall = time.time() - t0
                wrong = [g for g in got if g != want]
                rate = n * a.repeat / wall                        # (with the clients' start, about 0.5 s each)
                base = base or rate
                print('Q%s, %2d sessions: %6.1f s, %6.2f statements/s (%.2f of one session)%s' % (
                    q, n, wall, rate, rate / base, '  FAILED: %s' % wrong[0] if wrong else ''), flush=True)
                if wrong:
                    bad.append('Q%s, %d sessions: %s' % (q, n, wrong[0]))
                    raise SystemExit
    except SystemExit:
        pass
    finally:
        se.stop()
    if bad:
        print('FAILED: ' + '; '.join(bad))
        sys.exit(1)
    print('every session ended with the rows of one session')


if __name__ == '__main__':
    main()

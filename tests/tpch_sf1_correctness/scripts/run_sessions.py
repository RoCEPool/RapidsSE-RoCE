#!/usr/bin/env python3
"""More sessions than engine threads: every statement must end, with the rows of one session.

A job that forks a child job (every statement does) waits for the child in the operating system,
and its general thread with it. With as many statements at that point as the node has general
threads there was no thread left to run a child, and the node stood still: two sessions on two
threads stalled about every third run. A spare general thread now runs whenever no general
thread would otherwise be left (Scheduler::vThread_BlockingBegin). This run fails if a session does not end
in time or returns other rows than a single session did.

  TPCH_SE_THREADS=2 run_sessions.py --data-dir DIR [--sessions 2,4,8] [--queries 01,06] [--repeat 3]

Prints the statements per second of each number of sessions (one session = 1.00), the start of
the clients included: a guide only, the run is a test that every session ends.
"""
import argparse
import hashlib
import os
import re
import subprocess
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


def where_it_stands():
    """What every thread of the node does now: its state and CPU ticks from /proc, and its stack
    when gdb may attach. Printed once for sessions that do not end, so that a stall is never again
    seen without its evidence."""
    out = []
    if subprocess.run('command -v gdb', shell=True, capture_output=True).returncode:   # a CI runner
        subprocess.run('sudo -n apt-get install -y -qq gdb', shell=True, capture_output=True, timeout=300)
    for pid in subprocess.run(['pgrep', '-x', 'rapidsse'], capture_output=True, text=True).stdout.split():
        out.append('node process %s, threads (name, state, user+system ticks):' % pid)
        for t in sorted(os.listdir('/proc/%s/task' % pid), key=int):
            try:
                f = open('/proc/%s/task/%s/stat' % (pid, t)).read().rsplit(')', 1)
                x = f[1].split()
                out.append('  %s %-16s %s %d' % (t, f[0].split('(', 1)[1], x[0], int(x[11]) + int(x[12])))
            except (OSError, IndexError, ValueError):
                pass
        for cmd in (['gdb'], ['sudo', '-n', 'gdb']):
            try:
                r = subprocess.run(cmd + ['-p', pid, '-batch', '-ex', 'thread apply all bt 14'],
                                   capture_output=True, text=True, timeout=120)
            except (OSError, subprocess.TimeoutExpired):
                continue
            if 'Thread ' in r.stdout:
                out.append('\n'.join(l for l in r.stdout.splitlines() if not l.startswith('[New LWP')))
                break
        else:
            out.append('  (no stacks: gdb is not installed or may not attach)')
    return '\n'.join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--data-dir', required=True)
    ap.add_argument('--sessions', default='1,2,4,8')
    ap.add_argument('--queries', default='01,06')
    ap.add_argument('--repeat', type=int, default=10, help='statements of a session')
    ap.add_argument('--stall', type=int, default=60, help='seconds after which the threads of the node are printed')
    ap.add_argument('--timeout', type=int, default=240, help='seconds for one number of sessions')
    a = ap.parse_args()

    se.start(a.data_dir, os.path.join(tempfile.mkdtemp(prefix='se_sessions_'), 'node.log'))
    bad = []
    stall_at = a.stall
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
                while any(t.is_alive() for t in ts):
                    time.sleep(0.05)
                    if stall_at and time.time() - t0 > stall_at:
                        stall_at = 0                              # once a run
                        print('Q%s, %d sessions: no end after %d s' % (q, n, a.stall), flush=True)
                        print(where_it_stands(), flush=True)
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

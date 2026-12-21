#!/usr/bin/env python3
"""Why is one query slow at scale? Used by tag_ab.py --probe <query> on a loaded cluster.

It answers two questions with measurements of the machines the query runs on:

1. Why did the optimiser take this join order, and what do the others cost?
   Job tag /jo_costs lists every connected order with the rows it is estimated to read. The
   cheapest order of each starting table is then run with /jo_pick: its time, its stages, its
   rows against DuckDB's.
2. Where are the cores while the query runs?
   - per stage and partition (the "stageTime" lines of /stageTimes): handler time, when the
     partition's first and last call of the stage were. A partition has one thread at a time,
     so the handler time of all its stages over the time of the query is how busy it was.
   - the processor time of every thread of the nodes, sampled every 200 ms from
     /proc/<pid>/task/*/schedstat: cores in use over time, handlers or not, and how many
     threads were busy all the time (a single thread that everything waits for shows here).
   - the call stacks of every thread at three moments of the query (gdb, one per run, on a
     run that is not timed): what the threads that run are doing, where the others wait.

Everything is written to <out>/probe_q<query>.json; the text of the report is returned.
"""
import json, os, re, subprocess, sys, time
from decimal import Decimal

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'scripts'))
import common as c
import run_rapidsse as se
from ab_scale import run_with_stages, log_lines, new_log_lines

MAX_FORCED = int(os.environ.get('TPCH_PROBE_ORDERS', '6'))

# runs on the host of a node: the processor time of every thread of its rapidsse processes
SAMPLER = r'''
import glob, os, sys, time
dur, step = float(sys.argv[1]), float(sys.argv[2])
pids = [int(p) for p in os.popen('pgrep -x rapidsse').read().split()]
lo = len(sys.argv) > 3 and sys.argv[3] == 'lo'
def read():
    d = {}
    for pid in pids:
        for p in glob.glob('/proc/%d/task/*/schedstat' % pid):
            try:
                d[p] = int(open(p).read().split()[0])
            except Exception:
                pass
    return d
def net():
    # bytes received and sent by the interfaces that reach the other nodes (the loopback when
    # the nodes are on one host)
    rx = tx = 0
    for l in open('/proc/net/dev'):
        if ':' not in l:
            continue
        name, f = l.split(':')[0].strip(), l.split(':')[1].split()
        if (name == 'lo') == lo:
            rx += int(f[0]); tx += int(f[8])
    return rx, tx
t0 = time.time(); a = read(); ta = t0; first = dict(a); na = net()
while time.time() - t0 < dur:
    time.sleep(step)
    b = read(); tb = time.time(); nb = net()
    ns = [b[k] - a.get(k, b[k]) for k in b]
    w = (tb - ta) * 1e9
    print('S %.3f %.2f %d %d %.1f %.1f' % (tb, sum(ns) / w, sum(1 for x in ns if x > 0.9 * w), sum(1 for x in ns if x > 0.1 * w),
          (nb[0] - na[0]) / (tb - ta) / 1e6, (nb[1] - na[1]) / (tb - ta) / 1e6), flush=True)
    a, ta, na = b, tb, nb
tot = sorted(((a[k] - first.get(k, a[k])) / 1e9 for k in a), reverse=True)
print('T %d %s' % (len(tot), ' '.join('%.2f' % x for x in tot[:40])), flush=True)
'''

# runs on the host of a node: returns when its rapidsse processes use more than 1.5 cores (or after 60 s)
WAIT_BUSY = r'''
import glob, os, time
pids = [int(p) for p in os.popen('pgrep -x rapidsse').read().split()]
def cpu():
    n = 0
    for pid in pids:
        for p in glob.glob('/proc/%d/task/*/schedstat' % pid):
            try:
                n += int(open(p).read().split()[0])
            except Exception:
                pass
    return n
t0 = time.time(); a = cpu(); ta = t0
while time.time() - t0 < 60:
    time.sleep(0.05)
    b = cpu(); tb = time.time()
    if (b - a) / ((tb - ta) * 1e9) > 1.5:
        break
    a, ta = b, tb
'''

WAITS = ('futex', 'pthread_cond', '__lll_', 'nanosleep', 'epoll_wait', 'syscall', 'sched_yield', 'usleep', 'poll', 'select',
         'read', 'recv', 'accept', 'sem_wait', '__GI_', 'clock_nanosleep', '??', 'pthread_mutex', 'sigwait', 'pause')


def hosts():
    return [0] if se.SAME_HOST else list(range(se.NODES))


def start_on(i, script):
    p = subprocess.Popen(se.node_prefix(i) + ['bash', '-s'], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.DEVNULL, text=True)
    p.stdin.write(script)
    p.stdin.close()
    return p


def sampled_run(stmt, tags, timeout, seconds):
    """One run with every node's threads sampled: (wall s, per host: samples [(epoch, cores, threads busy
    > 90%, threads busy > 10%)], the processor seconds of the 40 busiest threads), the epoch of the start."""
    ps = [start_on(i, "python3 - %g 0.2 %s <<'PROBE_EOF'\n%s\nPROBE_EOF\n" % (seconds, 'lo' if se.SAME_HOST else 'net', SAMPLER)) for i in hosts()]
    time.sleep(0.6)
    t0 = time.time()
    rc, text, dt = se.shell(tags + stmt + ';', timeout)
    t1 = time.time()
    out = []
    for p in ps:
        try:
            lines = p.stdout.read().splitlines()
            p.wait(timeout=30)
        except Exception:
            lines = []
        s = [tuple(float(x) for x in l.split()[1:]) for l in lines if l.startswith('S ')]
        s = [x for x in s if t0 - 0.3 <= x[0] <= t1 + 0.3]
        top = [float(x) for l in lines if l.startswith('T ') for x in l.split()[2:]]
        smp = [[round(x[0] - t0, 2), x[1], int(x[2]), int(x[3])] + [round(v, 1) for v in x[4:6]] for x in s]
        tx = [x[5] for x in smp if len(x) > 5]
        out.append({'samples': smp, 'top_thread_s': top,
                    # MB sent by this host over the run, and its fastest 200 ms (MB/s)
                    'sent_mb': round(sum(tx) * 0.2, 1), 'sent_mb_s_peak': max(tx) if tx else None,
                    'sent_mb_s_busy_avg': round(sum(v for v in tx if v > 20) / max(1, sum(1 for v in tx if v > 20)), 1) if tx else None})
    return round(t1 - t0, 2), out


def stack_snapshot(stmt, tags, timeout, at_seconds):
    """One run; at_seconds after its start gdb prints the stack of every thread of every node's
    process. Per host: {'run': {frame: threads}, 'wait': {frame: threads}} (the innermost frame of
    the engine or the generated code)."""
    # (the client takes a varying half second to start: the wait begins when the node's threads
    # together use more than a core and a half, which is the query starting to run)
    script = ("python3 - <<'PROBE_EOF'\n%s\nPROBE_EOF\nsleep %.2f; G=gdb; [ \"$(id -u)\" = 0 ] || G='sudo -n gdb'; for p in $(pgrep -x rapidsse); do timeout 120 $G -p $p -batch "
              "-ex 'set pagination off' -ex 'thread apply all bt 14' 2>/dev/null; done\n" % (WAIT_BUSY, at_seconds))
    ps = [start_on(i, script) for i in hosts()]
    rc, text, dt = se.shell(tags + stmt + ';', timeout)
    res = []
    for p in ps:
        try:
            textg = p.stdout.read()
            p.wait(timeout=180)
        except Exception:
            textg = ''
        run, wait = {}, {}
        for th in re.split(r'\nThread \d+ ', '\n' + textg)[1:]:
            fr = re.findall(r'^#\d+\s+(?:0x[0-9a-f]+ in )?([^\s(]+)', th, re.M)
            if not fr:
                continue
            waiting = any(fr[0].startswith(w) or w in fr[0] for w in WAITS)
            own = [f for f in fr if not any(f.startswith(w) or w in f for w in WAITS)]
            key = ' < '.join(own[:3]) if own else fr[0]
            d = wait if waiting else run
            d[key] = d.get(key, 0) + 1
        res.append({'run': dict(sorted(run.items(), key=lambda kv: -kv[1])[:25]),
                    'wait': dict(sorted(wait.items(), key=lambda kv: -kv[1])[:25]),
                    'threads': sum(run.values()) + sum(wait.values())})
    return res


def partition_table(lines):
    """From the stageTime lines of one run. Per stage: partitions, handler ms summed, the most of
    one partition, start and end (ms from the first call of the query), busy = handler time over
    (partitions x the time the stage was open). And per partition thread (the lines of one stage
    come one per partition and node; the k-th busiest partitions of the stages are not the same
    partition, so the total is given as a whole): handler time of all stages over partitions x
    the time of the query."""
    st = {}
    # (nodes of one host that share a directory write one log: its lines come once per node)
    for l in dict.fromkeys(lines):
        m = re.search(r'stageTime (\S+) (\d+) us calls (\d+) rows (\d+) first (\d+) last (\d+)', l)
        if m:
            st.setdefault(m.group(1), []).append((int(m.group(2)), int(m.group(4)), int(m.group(5)), int(m.group(6))))
    if not st:
        return {}
    t0 = min(x[2] for v in st.values() for x in v)
    t1 = max(x[3] for v in st.values() for x in v)
    out = {'query_ms': round((t1 - t0) / 1000.0, 1), 'stages': {}}
    nmax = max(len(v) for v in st.values())
    work = 0
    for k, v in sorted(st.items()):
        f, e = min(x[2] for x in v), max(x[3] for x in v)
        w = sum(x[0] for x in v)
        work += w
        own = sorted(x[0] / max(1, x[3] - x[2]) for x in v)       # each partition: handler time over its own first..last call
        out['stages'][k] = {'partitions': len(v), 'rows': sum(x[1] for x in v), 'work_ms': round(w / 1000.0, 1),
                            'max_ms': round(max(x[0] for x in v) / 1000.0, 1), 'min_ms': round(min(x[0] for x in v) / 1000.0, 1),
                            'from_ms': round((f - t0) / 1000.0, 1), 'to_ms': round((e - t0) / 1000.0, 1),
                            'cores': round(w / max(1, e - f), 1),
                            'busy_in_own_span_median': round(own[len(own) // 2], 2)}
    out['partitions'] = nmax
    out['handler_cores_avg'] = round(work / max(1, t1 - t0), 1)
    out['partition_busy_avg'] = round(work / max(1, t1 - t0) / nmax, 2)
    return out


def costs_of(stmt, tags, timeout):
    n0 = log_lines()
    rc, text, dt = se.shell(tags + '/jo_costs\n' + stmt + ';', timeout)
    time.sleep(1)
    out = {}
    for l in new_log_lines(n0, 'joCost '):
        m = re.search(r'joCost (\d+) rows (\S+) network (\d+) explodes (\d+) : ([^|]*)(.*)$', l)
        if m:
            out[int(m.group(1))] = {'pick': int(m.group(1)), 'rows': float(m.group(2)), 'network': int(m.group(3)),
                                    'explodes': int(m.group(4)), 'order': m.group(5).strip(),
                                    # (the steps of the cost on more than one node: table, how the rows get
                                    # there, rows in, moved, lookups, rows read, rows out)
                                    'steps': m.group(6).strip(' |')}
    return sorted(out.values(), key=lambda x: (x['explodes'], x['rows'], x['network']))


def order_of_plan(lines):
    """The tables of an optimised pipeline of the trace, in the order of its scan and joins."""
    o = []
    for l in lines or []:
        m = re.search(r'\b(IndexScan|Scan|IndexJoin|HashJoin|KeyExists|KeyNotExists)\s+(\w+)', l)
        if m:
            o.append(m.group(2))
    return ' > '.join(o)


def run(q, cfgs, ref, order_by, timeout, out_dir, plan_lines=None):
    stmt = open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read().strip().rstrip(';')
    p = {'query': q, 'costs': {}, 'forced': [], 'configs': [l for l, _ in cfgs]}
    p['taken'] = {cfgs[i][0]: order_of_plan(pl) for i, pl in enumerate(plan_lines or []) if i < len(cfgs)}
    path = os.path.join(out_dir, 'probe_q%s.json' % q)

    def save():
        json.dump(p, open(path, 'w'), indent=1)

    def check(text):
        if q not in ref:
            return '-'
        try:
            rows = se.parse_rows(text)
            ok, msg = c.compare([list(map(str, r_)) for r_ in rows], ref[q], order_by, Decimal('0.01'))
            return 'equal' if ok else msg
        except Exception as e:
            return 'not compared: %s' % e

    # 0. the plan of each configuration, from the optimiser trace of one more run (the lines of
    # the stages, scans, joins and casts, kept as they are in probe_q<query>_plan_<config>.txt)
    for label, tags in cfgs:
        n0 = log_lines()
        se.shell(tags + '/optimiser_trace\n' + stmt + ';', timeout)
        time.sleep(1)
        tr = [re.sub(r'^\[[^]]*\] ?', '', l) for l in new_log_lines(n0, 'stage [SR][0-9]+ |Scan |IndexJoin |HashJoin |KeyExists|KeyNotExists|[|] *next|Optimised pipeline')]
        ends = [i for i, l in enumerate(tr) if 'Optimised pipeline' in l]
        last = tr[ends[-1]:] if ends else tr
        open(os.path.join(out_dir, 'probe_q%s_plan_%s.txt' % (q, re.sub(r'\W+', '_', label))), 'w').write('\n'.join(tr[-400:]) + '\n')
        if order_of_plan(last):
            p['taken'][label] = order_of_plan(last)
        print('probe Q%s %s takes: %s' % (q, label, p['taken'].get(label, '?')), flush=True)
        save()

    # 1. the costs of every order, in each configuration
    for label, tags in cfgs:
        cs = costs_of(stmt, tags, timeout)
        p['costs'][label] = {'orders': len(cs), 'cheapest': cs[:12]}
        heads = {}
        for x in cs:
            heads.setdefault(x['order'].split(' > ')[0], x)
        p['costs'][label]['cheapest_by_first_table'] = list(heads.values())
        open(os.path.join(out_dir, 'probe_q%s_costs_%s.txt' % (q, re.sub(r'\W+', '_', label))), 'w').write(
            ''.join('%d\t%.4e\t%d\t%d\t%s\t%s\n' % (x['pick'], x['rows'], x['network'], x['explodes'], x['order'], x.get('steps', '')) for x in cs))
        print('probe Q%s %s: %d orders, cheapest %s' % (q, label, len(cs), cs[0]['order'] if cs else '-'), flush=True)
        save()
        if not se.alive():
            return p

    # 2. the default plan of the last configuration: stages per partition, cores, stacks
    label, tags = cfgs[-1]
    ph = {}
    best = se.engine_time(tags + stmt, timeout, ph)
    p['default'] = {'config': label, 'best_ms': best}
    n0 = log_lines()
    rc, text, dt = se.shell('/stageTimes\n' + tags + stmt + ';', timeout)
    time.sleep(1)
    p['default']['partitions'] = partition_table(new_log_lines(n0, 'stageTime '))
    p['default']['duckdb'] = check(text)
    save()
    secs = max(3.0, (best or 5000) / 1000.0 + 3.0)
    wall, samples = sampled_run(stmt, tags, timeout, secs + 2)
    p['default']['threads'] = {'wall_s': wall, 'hosts': samples}
    save()
    print('probe Q%s default (%s): best %s ms, handler cores %s, partitions busy %s' % (
        q, label, best, p['default']['partitions'].get('handler_cores_avg'), p['default']['partitions'].get('partition_busy_avg')), flush=True)

    # 3. the cheapest order of each starting table, forced
    seen = set()
    for x in p['costs'][label]['cheapest_by_first_table'][:MAX_FORCED]:
        if not se.alive():
            break
        if x['order'] in seen:
            continue
        seen.add(x['order'])
        ftags = tags + '/jo_pick = %d\n' % x['pick']
        rc, text, dt = se.shell(ftags + stmt + ';', timeout)
        f = dict(x, first_wall_ms=int(dt * 1000), ok=rc == 0 and 'rror' not in text[:300], duckdb=check(text))
        if f['ok'] and se.alive():
            f['best_ms'] = se.engine_time(ftags + stmt, timeout, {})
            n0 = log_lines()
            se.shell('/stageTimes\n' + ftags + stmt + ';', timeout)
            time.sleep(1)
            lines = new_log_lines(n0, 'stageTime ')
            f['partitions'] = partition_table(lines)
        else:
            f['error'] = text[:300].replace('\n', ' ')
        p['forced'].append(f)
        print('probe Q%s forced %s: best %s ms, %s%s' % (q, x['order'], f.get('best_ms'), f['duckdb'],
                                                      ' ' + f.get('error', '') if not f['ok'] else ''), flush=True)
        save()
    # 4. the call stacks, last: a debugger that attaches stops the process, and what is
    # measured above must not depend on the nodes surviving that
    p['default']['stacks'] = []
    # (only when asked for, TPCH_PROBE_STACKS=1: at SF100 the debugger took minutes to attach to
    # a node of 133 GB and the nodes stood still meanwhile, nine minutes a query on 2026-12-21)
    for frac in ((0.3, 0.6, 0.85) if os.environ.get('TPCH_PROBE_STACKS') == '1' else ()):
        if not se.alive():
            break
        at = frac * (best or 3000) / 1000.0
        p['default']['stacks'].append({'at_fraction': frac, 'at_s': round(at, 2), 'hosts': stack_snapshot(stmt, tags, timeout, at)})
        save()
    return p


def report(p):
    q = p['query']
    md = ['## Probe of Q%s' % q, '']
    for label, d in p.get('costs', {}).items():
        md += ['### Join orders and their estimated cost, configuration "%s" (%d connected orders)' % (label, d['orders']), '',
               'The optimiser takes the order that reads the fewest rows; orders within 10% of each other are a tie that '
               'the network cost decides. "pick" is the number /jo_pick takes.', '',
               '| pick | rows read (estimate) | network | explodes | order |', '|---:|---:|---:|---:|---|']
        for x in d['cheapest'][:8]:
            md.append('| %d | %.3e | %d | %d | %s |' % (x['pick'], x['rows'], x['network'], x['explodes'], x['order']))
        md += ['', 'The cheapest order of each starting table:', '', '| pick | rows read (estimate) | network | order |', '|---:|---:|---:|---|']
        for x in d['cheapest_by_first_table']:
            md.append('| %d | %.3e | %d | %s |' % (x['pick'], x['rows'], x['network'], x['order']))
        md.append('')
    if p.get('taken'):
        md += ['The order the optimiser takes by itself: ' + '; '.join('"%s": %s' % kv for kv in p['taken'].items()), '']
    if p.get('forced'):
        d0 = p.get('default', {})
        md += ['### The cheapest order of each starting table, run', '',
               'The order the optimiser takes by itself: best %s ms.' % d0.get('best_ms'), '',
               '| order | estimate, rows | best, ms | handler ms of all stages | rows as DuckDB |', '|---|---:|---:|---:|---|']
        for f in p['forced']:
            w = sum(s['work_ms'] for s in (f.get('partitions') or {}).get('stages', {}).values())
            md.append('| %s | %.3e | %s | %.0f | %s |' % (f['order'], f['rows'], f.get('best_ms', f.get('error', '-')), w, f['duckdb']))
        md.append('')
    d = p.get('default')
    if d and d.get('partitions'):
        pt = d['partitions']
        md += ['### Where the cores are (the order the optimiser takes, configuration "%s")' % d['config'], '',
               'The query took %.0f ms from the first call of a stage to the last. %d partition threads; their handlers '
               'used %.1f cores on average, so a partition thread was in a handler %.0f%% of the time.'
               % (pt['query_ms'], pt['partitions'], pt['handler_cores_avg'], pt['partition_busy_avg'] * 100), '',
               '| Stage | partitions | rows | handler ms, sum | least / most of one partition | from - to, ms | cores (sum / time open) | '
               'median partition: handler time over its own first..last call |',
               '|---|---:|---:|---:|---:|---:|---:|---:|']
        for k, s in pt['stages'].items():
            md.append('| %s | %d | %d | %.0f | %.0f / %.0f | %.0f - %.0f | %.1f | %.0f%% |' % (
                k, s['partitions'], s['rows'], s['work_ms'], s['min_ms'], s['max_ms'], s['from_ms'], s['to_ms'], s['cores'],
                s['busy_in_own_span_median'] * 100))
        md.append('')
    if d and d.get('threads'):
        md += ['Processor time of every thread of the nodes, 200 ms samples (the client starts first; the engine works after it). '
               'Cores in use, threads busy more than 90% of the sample, threads busy more than 10%:', '']
        for i, h in enumerate(d['threads']['hosts']):
            if h.get('sent_mb') is not None:
                md += ['- host %d sent %.0f MB to the network; while it sent more than 20 MB/s: %s MB/s on average, %s MB/s in its fastest 200 ms'
                       % (i + 1, h['sent_mb'], h.get('sent_mb_s_busy_avg'), h.get('sent_mb_s_peak'))]
            md += ['- host %d: ' % (i + 1) + ', '.join('%.1fs %.1f/%d/%d' % (s[0], s[1], s[2], s[3]) for s in h['samples']),
                   '  - the busiest threads over the sampling (processor seconds): ' + ' '.join('%.1f' % x for x in h['top_thread_s'][:20])]
        md.append('')
    for s in (d or {}).get('stacks', []):
        md += ['Call stacks at %.0f%% of the query (%.2f s after the nodes became busy), threads by what they do:' % (s['at_fraction'] * 100, s['at_s']), '']
        for i, h in enumerate(s['hosts']):
            md += ['- host %d, %d threads' % (i + 1, h['threads']),
                   '  - running: ' + '; '.join('%d x %s' % (n, k) for k, n in list(h['run'].items())[:12]),
                   '  - waiting: ' + '; '.join('%d x %s' % (n, k) for k, n in list(h['wait'].items())[:12])]
        md.append('')
    return '\n'.join(md) + '\n'

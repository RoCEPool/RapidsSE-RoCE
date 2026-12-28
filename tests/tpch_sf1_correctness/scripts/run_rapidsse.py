#!/usr/bin/env python3
"""Steps 3, 4 and 6 of the test: run the 22 queries on RapidsSE and keep the evidence.

  run_rapidsse.py --out DIR [--data-dir DIR] [--queries 01,05] [--timeout SECONDS]

Every query goes through the SQL compiler and the execution engine of this repository's build
(bin/rapidsse), over JDBC, with the text in queries/. Per query this writes

  results/qNN.csv        the rows returned (only when the query returned without an error)
  plans/qNN.explain.txt  the plan of the SQL compiler (EXPLAIN)
  plans/qNN.pipeline.txt the pipeline of the run-time optimiser, as it was executed
  logs/qNN.log           everything the client printed

and run.json with the stage results, the failure class and the times.
"""
import argparse, csv, glob, io, json, os, re, subprocess, sys, time
import shlex
import common as c

ENV = dict(os.environ, SE_ENV_METACLUE='1', SE_ENV_INTKEY='1', SE_USERNAME='', SE_PASSWORD='')
PORT = os.environ.get('TPCH_SE_PORT', '9123')
PARTITIONS = int(os.environ.get('TPCH_SE_PARTITIONS', '2'))   # partitions of the one node
THREADS = int(os.environ.get('TPCH_SE_THREADS', '2'))
ENGINE_LOG = os.path.join(c.REPO, 'se.log')
# the JVM options of shell/seshell.sh (a short-lived client: serial collector,
# first JIT compiler only)
JVM_OPTIONS = os.environ.get('TPCH_SE_JVM_OPTIONS', '-XX:+UseSerialGC -XX:TieredStopAtLevel=1 -XX:-UsePerfData').split()


def shell(sql, timeout, node=0):
    """Runs SQL through the client of node `node` (0-based; the harness itself always uses node 1)."""
    t0 = time.time()
    p = subprocess.run(['timeout', str(timeout), 'java'] + JVM_OPTIONS + ['-cp', os.path.join(c.REPO, 'shell', '*'),
                        'com.rapidsdata.shell.RapidsShell', '--continueBatchOnError', '-s',
                        '-h', NODE_ADDRS[node], '-p', str(int(PORT) + (node if SAME_HOST else 0))],
                       input=sql, capture_output=True, text=True, env=ENV)
    # not rows: the JVM's own lines ("Picked up ...", and its log lines "[0.001s][warning]..."; several
    # clients started at once warned about the shared hsperfdata file, and the warning was read as a row)
    out = '\n'.join(l for l in p.stdout.splitlines()
                    if not l.startswith('Picked up') and not re.match(r'\[\d+\.\d+s\]\[', l))
    return p.returncode, out, time.time() - t0


# A cluster of several nodes: TPCH_SE_NODES (default 1). Node i has the address of the i-th entry
# of TPCH_SE_NODE_ADDRS (comma separated; default 127.0.0.1 for all, which puts them on this host
# with different ports) and is started through the command prefix TPCH_SE_NODE_PREFIX_<i>
# (i from 2; e.g. "ssh 10.0.0.12" or "sudo ip netns exec ns2"): empty means on this host. The
# other hosts need a checkout too: at the same path, or at TPCH_SE_NODE_DIR_<i> (aws/node_copy.sh makes one from
# this one). The client always talks to node 1.
NODES = int(os.environ.get('TPCH_SE_NODES', '1'))
NODE_ADDRS = (os.environ.get('TPCH_SE_NODE_ADDRS', '') or ','.join(['127.0.0.1'] * NODES)).split(',')
HOST = NODE_ADDRS[0]
SAME_HOST = len(set(NODE_ADDRS)) < len(NODE_ADDRS)   # nodes sharing an address need their own ports


COUNT_SECONDS = {}  # per table: wall time of the count(*) that follows the load


def node_dir(i):
    """The checkout node i runs from: TPCH_SE_NODE_DIR_<i> (i from 2), by default the path of this one. Two machines
    each have their own (same path or not); on one host, a second copy gives node 2 its own files (generated query
    libraries, logs) as a second machine would have."""
    return os.environ.get('TPCH_SE_NODE_DIR_%d' % (i + 1), '') or c.REPO


def node_prefix(i):
    return os.environ.get('TPCH_SE_NODE_PREFIX_%d' % (i + 1), '').split()


def on_node(i, script, **kw):
    """Runs a shell script on the host of node i (0-based)."""
    # the script goes in on standard input: ssh joins its arguments with spaces and the remote
    # shell would split a script passed as one argument
    return subprocess.run(node_prefix(i) + ['bash', '-s'], input=script, text=True, **kw)


def alive():
    if SAME_HOST:   # every node is a process of this host
        return on_node(0, '[ "$(pgrep -xc rapidsse)" -ge %d ]' % NODES).returncode == 0
    return all(on_node(i, 'pgrep -x rapidsse >/dev/null').returncode == 0 for i in range(NODES))


def stop():
    # A killed node with hundreds of GB mapped takes many seconds to go, and it holds its ports
    # until then: the next node started on them exits at once. So wait until no node is left.
    for i in ([0] if SAME_HOST else range(NODES)):
        on_node(i, 'pkill -9 -x rapidsse; for i in $(seq 300); do pgrep -x rapidsse > /dev/null || break; sleep 1; done; '
                   'sleep 1; rm -f /dev/shm/SE_*; true')


def node_command(i):
    """The command line of node i. One node keeps the multicast heartbeat it always had; a cluster
    uses the unicast heartbeat: one --heartbeat per node, this node first."""
    off = i if SAME_HOST else 0
    name = 'n%d' % (i + 1)
    cmd = ['setarch', 'x86_64', '-R', './rapidsse', '--partitionsPerNode', str(PARTITIONS), '--threads', str(THREADS),
           '--size', os.environ.get('TPCH_SE_SIZE', '6GB'), '--node', name, NODE_ADDRS[i], str(9101 + off),
           str(int(PORT) + off), '--name', name, '--start', '--munged', '--script', '--metadata',
           '--commands', '../commands', '--cid', '1']
    if NODES == 1:
        return cmd + ['--heartbeat', '239.255.10.10', '9201']
    for j in [i] + [k for k in range(NODES) if k != i]:
        cmd += ['--heartbeat', NODE_ADDRS[j], str(9201 + (j if SAME_HOST else 0))]
    return cmd


LOAD_SECONDS = []   # time of every schema load (create, load, index) of this process
LOADS = []          # the steps of every schema load, timed one by one (see load_schema)

# Where the indexes of schema.sql are made (TPCH_SE_LOAD_INDEXES):
#   before  as schema.sql has it: every index is created on the empty table, then the load
#           updates all of them row by row, then compactidx
#   after   the table is created and loaded first, then its indexes are created on the
#           loaded rows, then compactidx. Replicated tables (loadReplicated: region, nation)
#           keep their indexes before the load: an index created on a replicated table after
#           its load makes index joins from it return every row once per partition (SF1, 2
#           partitions: Q02, Q05, Q07, Q10, Q20 doubled, with the same plans as before)
#   none    no index and no compactidx at all (DuckDB's load builds none either)
LOAD_INDEXES = os.environ.get('TPCH_SE_LOAD_INDEXES', 'before')
# TPCH_SE_LOAD_STEPS=0: the whole schema in one client call, as before (one number only)
LOAD_STEPS = os.environ.get('TPCH_SE_LOAD_STEPS', '1') != '0'


def schema_steps(text, indexes=LOAD_INDEXES):
    """The statements of schema.sql as (table, kind, statement), in the order of the strategy
    `indexes`. kind: create table, create index, load, compactidx."""
    steps = []
    for s in (x.strip() for x in text.split(';')):
        if not s:
            continue
        w = s.split()
        kind = w[0].lower()
        if kind == 'create':
            kind = 'create index' if w[1].lower() in ('index', 'unique') else 'create table'
        elif kind in ('load', 'loadreplicated'):
            kind = 'load'
        m = (re.match(r'(?i)create\s+table\s+(\w+)', s) or re.search(r'(?i)\bon\s+(\w+)', s)
             if kind.startswith('create') else re.match(r'(?i)\w+\s+(\w+)', s))
        steps.append((m.group(1).lower(), kind, s))
    if indexes == 'before':
        return steps
    if indexes not in ('after', 'none'):
        raise SystemExit('TPCH_SE_LOAD_INDEXES must be before, after or none, not %r' % indexes)
    order = ['create table', 'load'] + (['create index', 'compactidx'] if indexes == 'after' else [])
    replicated = {t for t, k, s in steps if k == 'load' and s.lower().startswith('loadreplicated')}
    tables = list(dict.fromkeys(t for t, _, _ in steps))
    return [st for t in tables for st in ([x for x in steps if x[0] == t] if indexes == 'after' and t in replicated
                                          else [x for k in order for x in steps if x[0] == t and x[1] == k])]


def load_schema(data_dir):
    """Loads schema.sql in the order of LOAD_INDEXES. With LOAD_STEPS every statement goes in its
    own client call and is timed; the client's own start-up (a trivial statement, best of three) is
    taken off each. Returns the record kept in run.json under "load"."""
    # (TPCH_SE_SCHEMA: another schema file, as aws/ab_scale.py --base-schema uses)
    text = open(os.environ.get('TPCH_SE_SCHEMA') or os.path.join(c.SUITE, 'schema.sql')).read().replace('${DATA}', data_dir)
    steps = schema_steps(text)
    timeout = int(os.environ.get('TPCH_SE_LOAD_TIMEOUT', '5400'))
    rec = {'indexes': LOAD_INDEXES, 'stepwise': LOAD_STEPS}
    t0 = time.time()
    if not LOAD_STEPS:
        rc, out, _ = shell(';\n'.join(s for _, _, s in steps) + ';', timeout)
        rec.update(seconds=round(time.time() - t0, 1), error=error_of(out))
        return rec
    base = min(shell('select count(*) from nodes;', 60)[2] for _ in range(3))
    rows = []
    for t, kind, s in steps:
        rc, out, secs = shell(s + ';', timeout)
        rows.append({'table': t, 'kind': kind, 'statement': s[:120], 's': round(max(0.0, secs - base), 3),
                     'client_s': round(secs, 3), 'rc': rc, 'error': error_of(out)})
        if rows[-1]['error'] or rc:
            print('  load step failed: %s %s: rc %d %s' % (t, kind, rc, rows[-1]['error']), flush=True)
    by = {}
    for r in rows:
        d = by.setdefault(r['table'], {'create table': 0.0, 'create index': 0.0, 'load': 0.0, 'compactidx': 0.0})
        d[r['kind']] = round(d[r['kind']] + r['s'], 3)
    for d in by.values():
        d['total'] = round(sum(d.values()), 3)
    tot = {k: round(sum(d[k] for d in by.values()), 3) for k in ('create table', 'create index', 'load', 'compactidx',
                                                                  'total')}
    rec.update(seconds=tot['total'], wall_s=round(time.time() - t0, 1), client_startup_s=round(base, 3),
               by_table=by, by_kind=tot, steps=rows, errors=sum(1 for r in rows if r['error'] or r['rc']))
    print('  load steps (indexes %s), seconds, client start-up %.2f s taken off each of %d calls:'
          % (LOAD_INDEXES, base, len(rows)), flush=True)
    print('    %-9s %12s %12s %9s %10s %9s' % ('table', 'create table', 'create index', 'load', 'compactidx', 'total'))
    for t, d in list(by.items()) + [('ALL', tot)]:
        print('    %-9s %12.2f %12.2f %9.2f %10.2f %9.2f' % (t, d['create table'], d['create index'], d['load'],
                                                           d['compactidx'], d['total']), flush=True)
    return rec



def start_nodes(node_log, tries=3):
    """Starts TPCH_SE_NODES nodes (default one) with TPCH_SE_PARTITIONS partitions each (default two) and waits
    until they see each other. No table is made. When they do not come up (a port still held, say)
    they are stopped and started again, up to `tries` times in all."""
    for attempt in range(tries):
        if _start_nodes_once(node_log):
            return
        print('  start %d of %d failed%s' % (attempt + 1, tries, attempt + 1 < tries and ': again in 20 s' or ''), flush=True)
        if attempt + 1 < tries:
            stop()
            time.sleep(20)


def _start_nodes_once(node_log):
    stop()
    try:
        log_from = os.path.getsize(node_log)          # the log is appended to
    except OSError:
        log_from = 0
    for i in range(NODES):
        log = node_log if i == 0 else node_log.replace('.log', '%d.log' % (i + 1))
        env = ' '.join('%s=%s' % (k, shlex.quote(ENV[k])) for k in ('SE_ENV_METACLUE', 'SE_ENV_INTKEY'))
        # what the engine reads from its own environment goes to every node (a node reached
        # through ssh or sudo does not inherit this process's environment)
        env += ''.join(' %s=%s' % (k, shlex.quote(os.environ[k])) for k in ('SE_DATA_SOCKETS', 'SE_GENERAL_FLOOR') if k in os.environ)
        # the whole background job is detached from this process's pipes (and from an ssh session)
        script = '(cd %s && exec env %s nohup %s) >> %s 2>&1 < /dev/null &' % (
            shlex.quote(os.path.join(node_dir(i), 'bin')), env, ' '.join(shlex.quote(x) for x in node_command(i)), shlex.quote(log))
        on_node(i, 'mkdir -p %s; %s' % (shlex.quote(os.path.dirname(log)), script))
    # No statement before the nodes know each other. A statement that node 1 gets earlier never
    # ends ("NO SOCKET FOR NODE" in its log) and its tasks yield in a loop for good: every general
    # thread of node 1 was at 100% on an idle two-node cluster, and every time measured on two
    # nodes had those threads competing with the queries. Node 1 writes "Node <name> has been
    # added" when another node has joined: wait for that line for every other node.
    # (a log that cannot be read here: 20 s instead)
    for second in range(90):
        time.sleep(1)
        if NODES > 1:
            try:
                new_log = open(node_log, errors='replace').read()[log_from:]
                if second < 30 and any('Node n%d has been added' % (i + 1) not in new_log for i in range(1, NODES)):
                    continue                                   # (no such line after 30 s: ask the nodes anyway)
            except OSError:
                if second < 20:
                    continue
            time.sleep(2)
        # every node is listed twice by "nodes" once the cluster has formed
        out = shell('select * from nodes;', 20)[1]
        if '"NodeId"' in out and len(set(l.split(',')[0] for l in out.splitlines()[1:] if l.strip())) >= NODES:
            return True
    print('  the %d node(s) did not come up within 90 s' % NODES, flush=True)
    return False


def start(data_dir, node_log):
    """Starts the node(s) (start_nodes), loads the schema and the data through node 1. Returns the loaded row counts
    per table."""
    start_nodes(node_log)
    LOADS.append(load_schema(data_dir))
    LOAD_SECONDS.append(round(LOADS[-1]['seconds'], 1))
    print('  load: %.1f s' % LOAD_SECONDS[-1], flush=True)
    counts = {}
    # count(*) scans the whole table: 120 s is plenty at SF1, not for lineitem's 600 M rows at
    # SF100 (the first SF100 run on AWS got None for lineitem and blocked all 22 queries)
    count_timeout = int(os.environ.get('TPCH_SE_COUNT_TIMEOUT', str(max(120, int(120 * c.SCALE / 10)))))
    for t in c.SF1_ROWS:
        rc, raw, secs = shell('select count(*) from %s;' % t, count_timeout)
        out = raw.split()
        counts[t] = int(out[-1]) if out and out[-1].isdigit() else None
        COUNT_SECONDS[t] = round(secs, 2)   # the first statement on a table after its load
        if counts[t] is None:   # say why, so a report never shows a bare None again
            print('  count(*) of %s: no number after %.0f s (rc %d, timeout %d s): %s'
                  % (t, secs, rc, count_timeout, raw[-400:].replace('\n', ' | ')), flush=True)
    print('  count(*) after the load, s: %s' % ', '.join('%s %.1f' % kv for kv in COUNT_SECONDS.items()), flush=True)
    return counts


def parse_rows(out):
    lines = [l for l in out.splitlines() if l.strip() and l.strip() != 'Retrying command...']
    rows = list(csv.reader(io.StringIO('\n'.join(lines))))
    return [[None if v == 'null' else v for v in r] for r in rows[1:]]   # first line: column names


def error_of(out):
    for l in out.splitlines():
        if l.startswith('Error') or 'could not connect' in l.lower() or 'Socket' in l:
            return l.strip()[:300]
    return None


def run_query(q, sql, out_dir, timeout, data_dir, node_log):
    r = {'parser': 'NOT_RUN', 'binder': 'NOT_RUN', 'planner': 'NOT_RUN', 'optimizer': 'NOT_RUN',
         'physical_plan': 'NOT_RUN', 'runtime': 'NOT_RUN', 'class': 'NOT_RUN', 'error': None,
         'wall_ms': None, 'rows': None}
    log = []
    stmt = sql.strip().rstrip(';')

    # -- SQL compiler: parser, name binding, logical plan
    rc, out, _ = shell('explain ' + stmt + ';', 120)
    log.append('--- EXPLAIN\n' + out)
    err = error_of(out)
    if err:
        if 'EC_SYNTAX_ERROR' in err:
            r.update(parser='FAIL', **{'class': 'PARSE_ERROR'})
        elif re.search(r'does not exist|ambiguous|EC_NO_SUCH|not found', err, re.I):
            r.update(parser='PASS', binder='FAIL', **{'class': 'PLAN_ERROR'})
        else:
            r.update(parser='PASS', binder='PASS', planner='FAIL', **{'class': 'PLAN_ERROR'})
        r['error'] = err
        c.write(os.path.join(out_dir, 'logs', 'q%s.log' % q), '\n'.join(log))
        return r
    r.update(parser='PASS', binder='PASS', planner='PASS')
    c.write(os.path.join(out_dir, 'plans', 'q%s.explain.txt' % q), out + '\n')

    # -- run-time optimiser and plan: a run with the optimiser trace on
    # The engine starts its log file anew from time to time, so the trace is not found by an
    # offset: it is the pipeline that follows the last "<stmt> = ..." line of this statement.
    # When the log was restarted during the run, the traced run is repeated once.
    first_line = stmt.split('\n')[0].strip()
    for attempt in (1, 2):
        rc, out, _ = shell('/optimiser_trace\n' + stmt + ';', timeout)
        log.append('--- RUN WITH OPTIMISER TRACE\n' + out)
        trace = []
        if os.path.exists(ENGINE_LOG):
            with open(ENGINE_LOG, errors='replace') as f:
                # the log stamps the time into the text wherever a write starts, also inside a line
                trace = [re.sub(r'\[\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\] ?', '', l.rstrip('\n')) for l in f]
        try:
            s0 = max(i for i, l in enumerate(trace) if '<stmt> = ' in l and first_line in l)
            a = next(i for i, l in enumerate(trace) if i > s0 and 'Optimised pipeline' in l)
            b = next(i for i, l in enumerate(trace) if i > a and 'End of optimised pipeline' in l)
            if any('<stmt> = ' in l for l in trace[s0 + 1:a]):
                raise StopIteration          # that pipeline belongs to a later statement
            c.write(os.path.join(out_dir, 'plans', 'q%s.pipeline.txt' % q), '\n'.join(trace[a:b + 1]) + '\n')
            r.update(optimizer='PASS', physical_plan='PASS')
            break
        except (StopIteration, ValueError):
            if error_of(out) or not alive() or rc == 124:
                break
    crashed = not alive()
    err = error_of(out)
    if r['optimizer'] != 'PASS' and (err or crashed or rc == 124):
        r.update(optimizer='FAIL', error=err or 'no plan', **{'class': 'CRASH' if crashed else
                                                              'TIMEOUT' if rc == 124 else 'OPTIMIZER_ERROR'})
    if crashed:
        r['class'] = 'CRASH'
        start(data_dir, node_log)

    # -- execution: a plain run, which is the one that is timed and whose rows are compared
    if r['class'] == 'NOT_RUN':
        rc, out, dt = shell(stmt + ';', timeout)
        log.append('--- RUN\n' + out)
        err = error_of(out)
        r['wall_ms'] = int(dt * 1000)
        if not alive():
            r.update(runtime='FAIL', error=err or 'the node went down', **{'class': 'CRASH'})
            start(data_dir, node_log)
        elif rc == 124:
            r.update(runtime='FAIL', error='no result within %d s' % timeout, **{'class': 'TIMEOUT'})
        elif err:
            r.update(runtime='FAIL', error=err, **{'class': 'RUNTIME_ERROR'})
        else:
            rows = parse_rows(out)
            c.save_rows(os.path.join(out_dir, 'results', 'q%s.csv' % q), rows)
            r.update(runtime='PASS', rows=len(rows), **{'class': 'EXECUTED'})
            ph = {}
            r['engine_ms'] = engine_time(stmt, timeout, ph)
            # every phase of the best run and the engine time of each run, the first one first:
            # the first run after a load also decodes the columns it reads into the column cache
            r['engine_runs_ms'] = ph.pop('runs', [])
            # TPCH_STAGE_TIMES=1 (the scale run sets it): one more run with /stageTimes, so that the
            # report itself holds every stage's work, rows, start, end and gaps (aws/ab_scale.py)
            if os.environ.get('TPCH_STAGE_TIMES') == '1' and alive():
                try:
                    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'aws'))
                    import ab_scale
                    r['stages'] = ab_scale.run_with_stages(stmt, timeout)[3]
                except Exception as e:
                    r['stages_error'] = str(e)[:200]
            r['sched'] = ph.pop('sched', None)          # the scheduler's statistics (phase_times.py)
            r['phases_ms'] = {k: round(v, 1) for k, v in ph.items()}
    c.write(os.path.join(out_dir, 'logs', 'q%s.log' % q), '\n'.join(log) + '\n')
    return r


TIMED_RUNS = int(os.environ.get('TPCH_TIMED_RUNS', '3'))


def engine_time(stmt, timeout, phases_out=None):
    """Best of TIMED_RUNS runs of the time the engine spends on the statement, in ms: from the start
    of the SQL compiler to the end of the pipeline job, read from the /phaseTimes marks in the engine
    log (see phase_times.py). It leaves out the JDBC client (a new JVM per run, about half a second
    whose spread is larger than many queries) and the printing of the rows, so that it compares with
    DuckDB timed in process. None when no run left its marks. A dict passed as phases_out gets
    the best time of each phase of phase_times.phases (sql, optimise, execute, ...)."""
    import phase_times            # imports this module, so it is imported here and not at the top
    best = None
    for _ in range(TIMED_RUNS):
        n0 = sum(1 for _ in open(ENGINE_LOG, errors='replace')) if os.path.exists(ENGINE_LOG) else 0
        rc, out, dt = shell('/phaseTimes\n' + stmt + ';', timeout)
        time.sleep(0.3)               # the engine writes its log lines after the result is sent
        if rc or error_of(out) or not alive():
            break
        marks = phase_times.marks_since(n0)
        p = phase_times.phases(marks, dt * 1000)
        if p:
            span = p['wall'] - p['client']
            if phases_out is not None:
                phases_out.setdefault('runs', []).append(int(round(span)))
                if best is None or span < best:     # the phases of the best run, as one set
                    for k in [k for k in phases_out if k != 'runs']:
                        del phases_out[k]
                    phases_out.update(p)
            best = span if best is None else min(best, span)
    return None if best is None else int(round(best))


def run(out_dir, data_dir=c.DATA, queries=None, timeout=1200):
    os.makedirs(out_dir, exist_ok=True)
    node_log = os.path.join(out_dir, 'node.log')
    res = {'commit': c.git_commit(), 'started': time.strftime('%Y-%m-%d %H:%M:%S %Z'),
           'node': '%d node(s), %d partitions and %d threads each' % (NODES, PARTITIONS, THREADS), 'queries': {}}
    if not os.path.exists(os.path.join(c.REPO, 'bin', 'rapidsse')):
        res['blocked'] = 'bin/rapidsse is missing: build the source first'
    else:
        res['loaded_rows'] = start(data_dir, node_log)
        # Known defect: a scan that starts at a replicated table returns every row once per
        # partition, so count(*) of region and nation is the row count times the partitions.
        # The check accepts that and the report shows it under "Known defects".
        bad, res['warnings'] = {}, []
        for t, n in res['loaded_rows'].items():
            if n == c.SF1_ROWS[t] or (c.SCALE != 1 and n):
                continue
            if t in c.REPLICATED and n == c.SF1_ROWS[t] * PARTITIONS:
                res['warnings'].append('count(*) of the replicated table %s returns %d, not %d' % (t, n, c.SF1_ROWS[t]))
            else:
                bad[t] = n
        if bad:
            res['blocked'] = 'the loaded tables are not SF%g: %s' % (c.SCALE, bad)
        res['load_seconds'] = LOAD_SECONDS[-1]
        res['count_seconds'] = dict(COUNT_SECONDS)
        res['load'] = LOADS[0]
        res['reloads'] = LOADS[1:]   # after a crash
    if 'blocked' not in res:
        times = sorted(shell('select count(*) from region;', 60)[2] for _ in range(3))
        res['client_overhead_ms'] = int(times[1] * 1000)   # JDBC client start and a trivial query
    for q in (queries or c.QIDS):
        if 'blocked' in res:
            res['queries'][q] = {'class': 'BLOCKED', 'error': res['blocked']}
            continue
        if not alive():
            start(data_dir, node_log)
        sql = open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read()
        res['queries'][q] = run_query(q, sql, out_dir, timeout, data_dir, node_log)
        d = res['queries'][q]
        print('  Q%s %-15s %6s ms  %s' % (q, d['class'], d.get('wall_ms') or '-', d.get('error') or ''), flush=True)
    stop()
    c.write(os.path.join(out_dir, 'run.json'), json.dumps(res, indent=2) + '\n')
    return res


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', required=True)
    ap.add_argument('--data-dir', default=c.DATA)
    ap.add_argument('--queries')
    ap.add_argument('--timeout', type=int, default=1200)
    a = ap.parse_args()
    run(a.out, a.data_dir, a.queries.split(',') if a.queries else None, a.timeout)

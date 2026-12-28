#!/usr/bin/env python3
"""Two nodes: the data connections between them, and the broadcast by key that sends a node only
the rows it can need.

A node opens SE_DATA_SOCKETS (default 8) more connections to every other node; what a stage of
partition streams sends goes through them, each with its own receiver on the other side
(src/store/Node.cpp, DATACONN). A broadcast to a stage that goes by key through an index that
is declared unique (orders by o_orderkey in schema.sql), or with the job tag
/broadcast_keyed_unique, sends another node only the rows whose key is not on the sending node
(src/store/IndexTree.cpp, aExtern_BroadcastKeyedRemote).

Checked here, on the cluster the environment describes (TPCH_SE_NODES=2):
  1. the stages of a query that crosses the nodes say they send through the data connections;
  2. the queries that send most between the nodes give the same rows run one after the other,
     run in several sessions at once, and with /optimiser_off_broadcast_keyed_local (every row
     sent, as before; rows compared with the first serial run, which run_all.py compares with
     DuckDB);
  3. Q09 and Q21 send the other node fewer rows than they hand over by key, and with
     /optimiser_off_broadcast_keyed_local every row.

  cluster_data_conns_check.py [sessions [rounds]]
"""
import os, re, sys, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..', 'aws'))
import common as c
import run_rapidsse as se
from ab_scale import run_with_stages

QUERIES = ['09', '07', '21', '05', '03', '10', '16', '18']


def stmt_of(q):
    return open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read().strip().rstrip(';')


def rows_of(text):
    try:
        return se.parse_rows(text)
    except Exception:
        return text[:300]


def main():
    sessions = int(sys.argv[1]) if len(sys.argv) > 1 else 4
    rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 2
    if se.NODES < 2:
        print('TPCH_SE_NODES is %d: this check needs two nodes' % se.NODES)
        return 1
    data_dir = os.environ.get('TPCH_SF1_DATA') or c.DATA
    se.start(data_dir, os.path.join(c.SUITE, 'reports', 'data_conns_node.log'))
    failed = []

    # 1. and the reference rows
    ref = {}
    for q in QUERIES:
        rc, text, dt, st, lines = run_with_stages(stmt_of(q), 600, '', 'stageSend |keyedCast ')
        ref[q] = rows_of(text)
        if q == '09':
            send = [l for l in lines if 'stageSend ' in l]
            through_data = [l for l in send if 'the data connections' in l]
            print('Q09: %d stages say how they send, %d through the data connections' % (len(send), len(through_data)), flush=True)
            if os.environ.get('SE_DATA_SOCKETS', '8') != '0' and (not send or len(through_data) != len(send)):
                failed.append('Q09: not every stage sends through the data connections: %s' % send[:4])

    # 3. fewer rows to the other node; all of them with the switch off
    for q in ('09', '21'):
        for tags in ('', '/optimiser_off_broadcast_keyed_local\n'):
            # (on the table itself: its copy on o_orderkey, orders_by_o_orderkey, needs no broadcast)
            rc, text, dt, st, lines = run_with_stages(stmt_of(q), 600, '/optimiser_off_table_copy\n' + tags, 'keyedCast ')
            m = [re.search(r'toOtherNodes (\d+) of (\d+)', l) for l in set(lines)]
            kept, of = sum(int(x.group(1)) for x in m if x), sum(int(x.group(2)) for x in m if x)
            same = rows_of(text) == ref[q]
            print('Q%s %s: %d of %d rows sent to other nodes, rows %s' % (q, tags.strip() or 'as it is', kept, of, 'the same' if same else 'DIFFERENT'), flush=True)
            if not same:
                failed.append('Q%s %s: other rows' % (q, tags.strip()))
            if not tags and (not of or kept >= of):
                failed.append('Q%s: %d of %d rows sent to other nodes' % (q, kept, of))
            if tags and of:
                failed.append('Q%s with the switch off: rows were still left out (%d of %d)' % (q, kept, of))

    # 2. several sessions at once, half of the statements with the switch off
    lock = threading.Lock()
    count = [0]

    def session(k):
        for r in range(rounds):
            for q in QUERIES[k % len(QUERIES):] + QUERIES[:k % len(QUERIES)]:
                tags = '/optimiser_off_broadcast_keyed_local\n' if (k + r) % 2 else ''
                rc, text, dt = se.shell(tags + stmt_of(q) + ';', 900)
                rows = rows_of(text)
                with lock:
                    count[0] += 1
                    if rows != ref[q]:
                        failed.append('Q%s in session %d round %d%s: other rows: %s' % (
                            q, k, r, ' with the switch off' if tags else '', str(rows)[:200]))

    t0 = time.time()
    threads = [threading.Thread(target=session, args=(k,)) for k in range(sessions)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    print('%d statements in %d sessions in %.0f s, nodes alive: %s' % (count[0], sessions, time.time() - t0, se.alive()), flush=True)
    if not se.alive():
        failed.append('a node died')
    se.stop()
    for f in failed:
        print('FAILED: ' + f)
    print('data connections check: %s' % ('FAILED' if failed else 'passed'))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())

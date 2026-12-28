#!/usr/bin/env python3
"""StarRocks on the same machines and the same TPC-H data, for the three-way comparison with
DuckDB and RapidsSE (aws/starrocks_run.sh starts the cluster and calls this).

    starrocks.py tables                      create database tpch and its eight tables
    starrocks.py load <data dir> <streams>   stream load of the .tbl files, lineitem and orders
                                             in <streams> parts at once; then the row counts
    starrocks.py analyze                     full statistics of every table
    starrocks.py queries <out dir> <timeout> every query once, then three times: the best;
                                             rows compared with reference/expected_results

Environment: SR_FE (host of the frontend, default 127.0.0.1), SR_BUCKETS (buckets of lineitem
and orders, default 96; the other tables a quarter and an eighth of it).

The tables are the ones StarRocks' own TPC-H kit uses: duplicate key, hash distribution,
lineitem and orders colocated on the order key, part and partsupp on the part key, one replica.
The queries are the suite's own (queries/q*.sql); two spellings are rewritten (dialect()).
"""
import decimal
import json
import os
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'scripts'))
import common as c  # noqa: E402

FE = os.environ.get('SR_FE', '127.0.0.1')
B = int(os.environ.get('SR_BUCKETS', '96'))

TABLES = [
    ('region', 'r_regionkey int not null, r_name varchar(25) not null, r_comment varchar(152)',
     'r_regionkey', 1, None),
    ('nation', 'n_nationkey int not null, n_name varchar(25) not null, n_regionkey int not null, '
               'n_comment varchar(152)', 'n_nationkey', 1, None),
    ('supplier', 's_suppkey int not null, s_name varchar(25) not null, s_address varchar(40) not null, '
                 's_nationkey int not null, s_phone varchar(15) not null, s_acctbal decimal(15,2) not null, '
                 's_comment varchar(101) not null', 's_suppkey', max(1, B // 8), None),
    ('customer', 'c_custkey int not null, c_name varchar(25) not null, c_address varchar(40) not null, '
                 'c_nationkey int not null, c_phone varchar(15) not null, c_acctbal decimal(15,2) not null, '
                 'c_mktsegment varchar(10) not null, c_comment varchar(117) not null', 'c_custkey',
     max(1, B // 4), None),
    ('part', 'p_partkey int not null, p_name varchar(55) not null, p_mfgr varchar(25) not null, '
             'p_brand varchar(10) not null, p_type varchar(25) not null, p_size int not null, '
             'p_container varchar(10) not null, p_retailprice decimal(15,2) not null, '
             'p_comment varchar(23) not null', 'p_partkey', max(1, B // 4), 'tpch_part'),
    ('partsupp', 'ps_partkey int not null, ps_suppkey int not null, ps_availqty int not null, '
                 'ps_supplycost decimal(15,2) not null, ps_comment varchar(199) not null', 'ps_partkey',
     max(1, B // 4), 'tpch_part'),
    ('orders', 'o_orderkey bigint not null, o_orderdate date not null, o_custkey int not null, '
               'o_orderstatus varchar(1) not null, o_totalprice decimal(15,2) not null, '
               'o_orderpriority varchar(15) not null, o_clerk varchar(15) not null, '
               'o_shippriority int not null, o_comment varchar(79) not null', 'o_orderkey', B, 'tpch_order'),
    ('lineitem', 'l_shipdate date not null, l_orderkey bigint not null, l_linenumber int not null, '
                 'l_partkey int not null, l_suppkey int not null, l_quantity decimal(15,2) not null, '
                 'l_extendedprice decimal(15,2) not null, l_discount decimal(15,2) not null, '
                 'l_tax decimal(15,2) not null, l_returnflag varchar(1) not null, '
                 'l_linestatus varchar(1) not null, l_commitdate date not null, l_receiptdate date not null, '
                 'l_shipinstruct varchar(25) not null, l_shipmode varchar(10) not null, '
                 'l_comment varchar(44) not null', 'l_orderkey', B, 'tpch_order'),
]
# the columns of the .tbl files, in the order of the file (a line ends with the separator)
FILE_COLS = {
    'region': 'r_regionkey,r_name,r_comment',
    'nation': 'n_nationkey,n_name,n_regionkey,n_comment',
    'supplier': 's_suppkey,s_name,s_address,s_nationkey,s_phone,s_acctbal,s_comment',
    'customer': 'c_custkey,c_name,c_address,c_nationkey,c_phone,c_acctbal,c_mktsegment,c_comment',
    'part': 'p_partkey,p_name,p_mfgr,p_brand,p_type,p_size,p_container,p_retailprice,p_comment',
    'partsupp': 'ps_partkey,ps_suppkey,ps_availqty,ps_supplycost,ps_comment',
    'orders': 'o_orderkey,o_custkey,o_orderstatus,o_totalprice,o_orderdate,o_orderpriority,o_clerk,'
              'o_shippriority,o_comment',
    'lineitem': 'l_orderkey,l_partkey,l_suppkey,l_linenumber,l_quantity,l_extendedprice,l_discount,l_tax,'
                'l_returnflag,l_linestatus,l_shipdate,l_commitdate,l_receiptdate,l_shipinstruct,l_shipmode,'
                'l_comment',
}


def connect(db=None):
    import pymysql
    return pymysql.connect(host=FE, port=9030, user='root', password='', database=db, autocommit=True,
                           read_timeout=7200)


def say(*a):
    print(time.strftime('%H:%M:%S', time.gmtime()), *a, flush=True)


def tables():
    with connect() as con, con.cursor() as cur:
        cur.execute('create database if not exists tpch')
        cur.execute('use tpch')
        for name, cols, key, buckets, group in TABLES:
            first = cols.split()[0]
            cur.execute('drop table if exists %s force' % name)
            cur.execute('create table %s (%s) duplicate key(%s) distributed by hash(%s) buckets %d '
                        'properties ("replication_num" = "1"%s)'
                        % (name, cols, first, key, buckets,
                           ', "colocate_with" = "%s"' % group if group else ''))
    say('tables: 8 created, lineitem and orders in %d buckets' % B)


def stream(name, path, part=None, parts=1):
    """One stream load; with parts > 1, part k of the file (whole lines), through split."""
    label = 'tpch_%s_%d_%d' % (name, part or 0, int(time.time()))
    curl = ('curl -sS --location-trusted -u root: -H "Expect: 100-continue" -H "label: %s" '
            '-H "column_separator: |" -H "columns: %s,tail" -H "timeout: 14400" -H "max_filter_ratio: 0" '
            '-T %s -XPUT http://%s:8030/api/tpch/%s/_stream_load'
            % (label, FILE_COLS[name], '-' if parts > 1 else "'%s'" % path, FE, name))
    cmd = curl if parts == 1 else "split -n l/%d/%d '%s' | %s" % (part, parts, path, curl)
    out = subprocess.run(['bash', '-c', cmd], capture_output=True, text=True).stdout
    try:
        r = json.loads(out)
    except ValueError:
        raise SystemExit('stream load of %s: %s' % (name, out[:400]))
    if r.get('Status') not in ('Success', 'Publish Timeout'):
        raise SystemExit('stream load of %s: %s' % (name, json.dumps(r)[:600]))
    return int(r.get('NumberLoadedRows', 0))


def load(data_dir, streams):
    t_all = time.time()
    for name, *_ in TABLES:
        path = os.path.join(data_dir, name + '.tbl')
        parts = streams if os.path.getsize(path) > (1 << 30) else 1
        t0 = time.time()
        with ThreadPoolExecutor(parts) as ex:
            rows = sum(ex.map(lambda k: stream(name, path, k, parts), range(1, parts + 1)))
        say('load: %s %d rows in %.1f s (%d streams)' % (name, rows, time.time() - t0, parts))
    with connect('tpch') as con, con.cursor() as cur:
        for name, *_ in TABLES:
            cur.execute('select count(*) from ' + name)
            say('count(*) %s: %d' % (name, cur.fetchone()[0]))
    say('load: total %.1f s' % (time.time() - t_all))


def analyze():
    t0 = time.time()
    with connect('tpch') as con, con.cursor() as cur:
        for name, *_ in TABLES:
            cur.execute('analyze full table %s with sync mode' % name)
            cur.fetchall()
    say('analyze: %.1f s' % (time.time() - t0))


def text(v):
    if v is None:
        return None
    if isinstance(v, decimal.Decimal):
        return format(v, 'f')
    return str(v)


def dialect(sql):
    """The two spellings of the suite's queries StarRocks does not parse; the meaning is the same."""
    sql = re.sub(r"(interval\s+'\d+'\s+day)\s*\(\d+\)", r'\1', sql, flags=re.I)
    return re.sub(r'substring\s*\(\s*([\w.]+)\s+from\s+(\d+)\s+for\s+(\d+)\s*\)', r'substring(\1, \2, \3)', sql, flags=re.I)


def queries(out_dir, timeout):
    os.makedirs(os.path.join(out_dir, 'results'), exist_ok=True)
    src = json.load(open(os.path.join(c.EXPECTED, 'source.json')))
    tol = decimal.Decimal(src['numeric_tolerance']) if src.get('numeric_tolerance') else None
    order_by = json.load(open(os.path.join(c.QUERIES, 'order_by.json')))
    best, first, status = {}, {}, {}
    con = connect('tpch')
    cur = con.cursor()
    cur.execute('set query_timeout = %d' % timeout)
    cur.execute('select current_version()')
    version = cur.fetchone()[0]
    for q in c.QIDS:
        sql = dialect(open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read().strip().rstrip(';'))
        times, rows = [], None
        try:
            for k in range(4):
                t0 = time.time()
                cur.execute(sql)
                rows = cur.fetchall()
                times.append((time.time() - t0) * 1000)
        except Exception as e:  # the query is reported, the others still run
            status[q] = 'ERROR: %s' % str(e)[:300]
            say('Q%s %s' % (q, status[q]))
            con = connect('tpch')
            cur = con.cursor()
            cur.execute('set query_timeout = %d' % timeout)
            continue
        got = [[text(v) for v in r] for r in rows]
        c.save_rows(os.path.join(out_dir, 'results', 'q%s.csv' % q), got)
        ok, msg = c.compare(c.load_rows(os.path.join(out_dir, 'results', 'q%s.csv' % q)),
                            c.load_rows(os.path.join(c.EXPECTED, 'q%s.csv' % q)), order_by.get(q), tol)
        first[q], best[q] = round(times[0], 1), round(min(times[1:]), 1)
        status[q] = 'PASS' if ok else 'WRONG_RESULT: %s' % str(msg)[:300]
        say('Q%s %s first %.0f ms, best of three %.0f ms' % (q, status[q].split(':')[0], first[q], best[q]))
    json.dump({'version': version, 'best_ms': best, 'first_ms': first, 'status': status},
              open(os.path.join(out_dir, 'starrocks.json'), 'w'), indent=1)
    passed = sum(1 for q in c.QIDS if status.get(q) == 'PASS')
    say('StarRocks %s: %d/22 rows as the reference, total of the best %.0f ms'
        % (version, passed, sum(best.values())))
    three(out_dir, version, best, status)


def three(out_dir, version, best, status):
    """The table of the three engines, from the last report of run_all.py (reports/LATEST.json)."""
    try:
        s = json.load(open(os.path.join(c.REPORTS, 'LATEST.json')))
    except (OSError, ValueError):
        s = {}

    def of(d, q):
        v = (d or {}).get('Q' + q, (d or {}).get(q))
        return float(v) if v not in (None, '') else None
    md = ['## DuckDB, RapidsSE and StarRocks on the same data and machines', '',
          'Milliseconds, the best run of each query. DuckDB on one machine; RapidsSE and StarRocks (%s) '
          'on all the machines of the run.' % version, '',
          '| Query | DuckDB | RapidsSE | StarRocks | RapidsSE / DuckDB | RapidsSE / StarRocks | StarRocks rows |',
          '|---|---:|---:|---:|---:|---:|---|']
    tot = [0.0, 0.0, 0.0]
    whole = True
    for q in c.QIDS:
        d, r, x = of(s.get('duckdb_ms'), q), of(s.get('engine_ms'), q), best.get(q)
        if None in (d, r, x):
            whole = False
        else:
            tot = [tot[0] + d, tot[1] + r, tot[2] + x]
        f = lambda v: '%.0f' % v if v is not None else '-'  # noqa: E731
        ratio = lambda a, b: '%.2f' % (a / b) if a is not None and b else '-'  # noqa: E731
        md.append('| Q%s | %s | %s | %s | %s | %s | %s |' % (q, f(d), f(r), f(x), ratio(r, d), ratio(r, x),
                                                             'same' if status.get(q) == 'PASS' else status.get(q, '-')))
    md.append('| **Total**%s | **%.0f** | **%.0f** | **%.0f** | **%s** | **%s** | |'
              % ('' if whole else ' of the queries all three ran', tot[0], tot[1], tot[2],
                 '%.2f' % (tot[1] / tot[0]) if tot[0] else '-', '%.2f' % (tot[1] / tot[2]) if tot[2] else '-'))
    open(os.path.join(out_dir, 'three.md'), 'w').write('\n'.join(md) + '\n')
    say('three engines: DuckDB %.0f ms, RapidsSE %.0f ms, StarRocks %.0f ms' % tuple(tot))


if __name__ == '__main__':
    what = sys.argv[1]
    if what == 'tables':
        tables()
    elif what == 'load':
        load(sys.argv[2], int(sys.argv[3]))
    elif what == 'analyze':
        analyze()
    elif what == 'queries':
        queries(sys.argv[2], int(sys.argv[3]))
    else:
        raise SystemExit(__doc__)

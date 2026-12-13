#!/usr/bin/env python3
"""Produce the reference results in reference/expected_results/ from a source that is independent
of RapidsSE.

  run_reference.py [--engine duckdb|official] [--data-dir DIR] [--out DIR]

duckdb    Loads the same .tbl files into DuckDB and runs the same 22 queries. This is the
          reference the acceptance asks for. It needs the Python package duckdb.
official  The answer set that ships with DBGEN (dbgen/answers), which the TPC publishes for scale
          factor 1 and the default substitution parameters used in queries/. Its values are
          rounded to two decimals.

Without --engine, duckdb is used when it can be imported; otherwise the committed DuckDB results
are kept as they are, and only when there are none, official. source.json records
which one produced the files and the numeric tolerance that goes with it.
"""
import argparse, json, os, re, shutil, subprocess, sys, time
import common as c

# DuckDB's time per query on this machine, filled when DuckDB ran here (not saved with the
# reference rows: it belongs to a run, not to the reference)
TIMES_MS = {}
FIRST_MS = {}   # per query: the first execution after the load (TIMES_MS: best of three more)
LOAD_BY_TABLE = {}   # DuckDB's load of each table, seconds (create and insert from the .tbl file)

DDL = {
    'region': 'r_regionkey INTEGER, r_name VARCHAR, r_comment VARCHAR',
    'nation': 'n_nationkey INTEGER, n_name VARCHAR, n_regionkey INTEGER, n_comment VARCHAR',
    'supplier': 's_suppkey INTEGER, s_name VARCHAR, s_address VARCHAR, s_nationkey INTEGER, s_phone VARCHAR, '
                's_acctbal DECIMAL(15,2), s_comment VARCHAR',
    'customer': 'c_custkey INTEGER, c_name VARCHAR, c_address VARCHAR, c_nationkey INTEGER, c_phone VARCHAR, '
                'c_acctbal DECIMAL(15,2), c_mktsegment VARCHAR, c_comment VARCHAR',
    'part': 'p_partkey INTEGER, p_name VARCHAR, p_mfgr VARCHAR, p_brand VARCHAR, p_type VARCHAR, p_size INTEGER, '
            'p_container VARCHAR, p_retailprice DECIMAL(15,2), p_comment VARCHAR',
    'partsupp': 'ps_partkey INTEGER, ps_suppkey INTEGER, ps_availqty INTEGER, ps_supplycost DECIMAL(15,2), '
                'ps_comment VARCHAR',
    'orders': 'o_orderkey INTEGER, o_custkey INTEGER, o_orderstatus VARCHAR, o_totalprice DECIMAL(15,2), '
              'o_orderdate DATE, o_orderpriority VARCHAR, o_clerk VARCHAR, o_shippriority INTEGER, o_comment VARCHAR',
    'lineitem': 'l_orderkey INTEGER, l_partkey INTEGER, l_suppkey INTEGER, l_linenumber INTEGER, '
                'l_quantity DECIMAL(15,2), l_extendedprice DECIMAL(15,2), l_discount DECIMAL(15,2), '
                'l_tax DECIMAL(15,2), l_returnflag VARCHAR, l_linestatus VARCHAR, l_shipdate DATE, '
                'l_commitdate DATE, l_receiptdate DATE, l_shipinstruct VARCHAR, l_shipmode VARCHAR, l_comment VARCHAR',
}


def official(out):
    for q in c.QIDS:
        path = os.path.join(c.REPO, 'dbgen', 'answers', 'q%d.out' % int(q))
        lines = open(path).read().splitlines()
        rows = [[v.strip() for v in l.split('|')] for l in lines[1:] if l.strip()]
        c.save_rows(os.path.join(out, 'q%s.csv' % q), rows)
    return {'engine': 'official TPC-H answer set (dbgen/answers), scale factor 1, default parameters',
            'numeric_tolerance': '0.01'}


def load_statements(data_dir):
    """(table, create, insert) of DuckDB's load: no index, as DuckDB does not need one."""
    out = []
    for t, ddl in DDL.items():
        # DBGEN ends every line with the delimiter: read it as one extra, empty column
        cols = ', '.join("'%s': '%s'" % tuple(x.strip().split(' ', 1)) for x in ddl.split(', '))
        names = ', '.join(x.strip().split(' ', 1)[0] for x in ddl.split(', '))
        out.append((t, 'create table %s (%s)' % (t, ddl),
                    "insert into %s select %s from read_csv('%s', delim='|', header=false, "
                    "columns={%s, 'eol': 'VARCHAR'})" % (t, names, os.path.join(data_dir, t + '.tbl'), cols)))
    return out


def query_sql(q):
    sql = open(os.path.join(c.QUERIES, 'q%s.sql' % q)).read()
    return re.sub(r"(interval '\d+' day) \(\d+\)", r'\1', sql)   # DuckDB has no interval precision


def duckdb_cli():
    """DuckDB's command-line client: TPCH_DUCKDB_CLI, or duckdb on the PATH."""
    p = os.environ.get('TPCH_DUCKDB_CLI') or shutil.which('duckdb')
    return p if p and os.access(p, os.X_OK) else None


def duckdb_cli_times(data_dir, cli):
    """DuckDB's load (per table) and query times through its command-line client, where the Python
    package is not installed: the same statements as duckdb_reference, in one in-memory session,
    timed by .timer on (1 ms resolution), each query once and then three more times, the best of
    the three kept. The rows are not taken from it: the reference rows stay as they are."""
    script = ['.timer on', 'PRAGMA threads=%d;' % (os.cpu_count() or 1)]
    loads = load_statements(data_dir)
    for _, create, insert in loads:
        script += [create + ';', insert + ';']
    script.append('.output /dev/null')
    for q in c.QIDS:
        script += [query_sql(q).strip().rstrip(';') + ';'] * 4
    p = subprocess.run([cli], input='\n'.join(script) + '\n', capture_output=True, text=True)
    real = [float(x) for x in re.findall(r'Run Time \(s\): real ([\d.]+)', p.stdout + p.stderr)]
    want = 1 + 2 * len(loads) + 4 * len(c.QIDS)
    if len(real) != want or 'Error' in p.stderr:
        raise RuntimeError('DuckDB CLI: %d timings, expected %d: %s' % (len(real), want, p.stderr[-1500:]))
    real = real[1:]   # the PRAGMA
    for i, (t, _, _) in enumerate(loads):
        LOAD_BY_TABLE[t] = round(real[2 * i] + real[2 * i + 1], 3)
    load_s = round(sum(LOAD_BY_TABLE.values()), 1)
    real = real[2 * len(loads):]
    for i, q in enumerate(c.QIDS):
        FIRST_MS[q] = round(real[4 * i] * 1000, 1)   # the first execution after the load
        TIMES_MS[q] = round(min(real[4 * i + 1:4 * i + 4]) * 1000, 1)
    ver = subprocess.run([cli, '--version'], capture_output=True, text=True).stdout.split()[0]
    print('   DuckDB CLI %s load: %.1f s %s' % (ver, load_s, json.dumps(LOAD_BY_TABLE)), flush=True)
    return {'engine_times': 'DuckDB CLI ' + ver.lstrip('v'), 'load_seconds': load_s,
            'load_by_table_s': dict(LOAD_BY_TABLE), 'times_ms': dict(TIMES_MS)}


def duckdb_reference(data_dir, out):
    import duckdb
    con = duckdb.connect()
    t0 = time.time()
    for t, create, insert in load_statements(data_dir):
        t1 = time.time()
        con.execute(create)
        con.execute(insert)
        LOAD_BY_TABLE[t] = round(time.time() - t1, 3)
    load_s = round(time.time() - t0, 1)
    print('   DuckDB load: %.1f s %s' % (load_s, json.dumps(LOAD_BY_TABLE)), flush=True)
    for q in c.QIDS:
        sql = query_sql(q)
        t0 = time.time()
        rows = [['NULL' if v is None else str(v) for v in r] for r in con.execute(sql).fetchall()]
        FIRST_MS[q] = round((time.time() - t0) * 1000, 1)   # the first execution after the load
        c.save_rows(os.path.join(out, 'q%s.csv' % q), rows)
        # the time of the query on this machine: the best of three more executions
        best = None
        for _ in range(3):
            t0 = time.time()
            con.execute(sql).fetchall()
            dt = (time.time() - t0) * 1000
            best = dt if best is None or dt < best else best
        TIMES_MS[q] = round(best, 1)
        # DuckDB's own account of the query, operator by operator (time and rows), to set
        # against the stage times of RapidsSE: duckdb_profile/q<NN>.txt next to <out>
        pdir = os.path.join(os.path.dirname(os.path.abspath(out)), 'duckdb_profile')   # next to <out>: not a result
        try:
            prof = con.execute('EXPLAIN ANALYZE ' + sql).fetchall()
            os.makedirs(pdir, exist_ok=True)
            c.write(os.path.join(pdir, 'q%s.txt' % q), '\n'.join(str(r[-1]) for r in prof) + '\n')
        except Exception as e:
            print('   DuckDB profile of Q%s not taken: %s' % (q, str(e)[:120]), flush=True)
        # the same as JSON: the operators' times in seconds to the microsecond (the text rounds
        # them to tens of ms, too coarse at SF1)
        try:
            jf = os.path.join(pdir, 'q%s.json' % q)
            con.execute("PRAGMA enable_profiling='json'")
            con.execute("PRAGMA profiling_output='%s'" % jf)
            con.execute(sql).fetchall()
            con.execute('PRAGMA disable_profiling')
        except Exception as e:
            print('   DuckDB JSON profile of Q%s not taken: %s' % (q, str(e)[:120]), flush=True)
    con.close()   # frees DuckDB's memory before RapidsSE loads the same data
    return {'engine': 'DuckDB ' + duckdb.__version__, 'numeric_tolerance': '0.01', 'load_seconds': load_s,
            'load_by_table_s': dict(LOAD_BY_TABLE), 'times_ms': dict(TIMES_MS)}


def run(engine=None, data_dir=c.DATA, out=c.EXPECTED):
    os.makedirs(out, exist_ok=True)
    if engine is None:
        try:
            import duckdb  # noqa: F401
            engine = 'duckdb'
        except ImportError:
            # DuckDB is not installed here: keep the DuckDB results that are committed (the
            # workflow tpch-reference produces them); the official answer set is the last resort
            src_path = os.path.join(out, 'source.json')
            if os.path.exists(src_path):
                src = json.load(open(src_path))
                if src['engine'].startswith('DuckDB'):
                    # DuckDB's command-line client, when there is one, still gives the times
                    cli = duckdb_cli()
                    if cli:
                        src.update(duckdb_cli_times(data_dir, cli))
                    return src
            engine = 'official'
    src = duckdb_reference(data_dir, out) if engine == 'duckdb' else official(out)
    src['queries'] = 'tests/tpch_sf1_correctness/queries (TPC-H validation parameters)'
    c.write(os.path.join(out, 'source.json'), json.dumps(src, indent=2) + '\n')
    return src


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--engine', choices=['duckdb', 'official'])
    ap.add_argument('--data-dir', default=c.DATA)
    ap.add_argument('--out', default=c.EXPECTED)
    a = ap.parse_args()
    print(run(a.engine, a.data_dir, a.out))

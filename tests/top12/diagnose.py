#!/usr/bin/env python3
"""Additional local plans, stage metrics and SQL edge checks outside timed runs."""
from pathlib import Path
import os,sys,subprocess,json,glob,shutil,time
from collections import Counter
suite=Path(__file__).resolve().parents[1]/'tpch_sf1_correctness'
sys.path[:0]=[str(suite/'scripts'),str(suite/'aws')]
import run_rapidsse as se, common as c, ab_scale, duckdb
data,out,reference=map(lambda x:Path(x).resolve(),sys.argv[1:4])
out.mkdir(parents=True,exist_ok=False)
if not subprocess.call(['pgrep','-x','rapidsse']) or glob.glob('/dev/shm/SE_*'):
    sys.exit('Dedicated idle machine required')
def bag(rows):return Counter(tuple(map(c.norm,row)) for row in rows)
def check(name,sql,expected,folder):
    rc,raw,_=se.shell(sql+';',600)
    (folder/(name+'.txt')).write_text(raw)
    passed=not rc and not se.error_of(raw) and bag(se.parse_rows(raw))==bag(expected)
    print(folder.name,name,'PASS' if passed else 'FAIL',flush=True)
    if not se.alive():raise RuntimeError('engine exited')
    return passed
def edge(folder):
    db=duckdb.connect()
    ddl=['create table edge_a (k integer, v decimal(15,2))','create table edge_b (k integer)',
         'create index ixedgea on edge_a(k)','create index ixedgeb on edge_b(k)']
    for stmt in ddl:db.execute(stmt)
    def send(sql):
        rc,raw,_=se.shell(sql,300)
        with (folder/'setup.txt').open('a') as f:print(raw,file=f)
        if rc or se.error_of(raw):raise RuntimeError(raw[-300:])
    send(';\n'.join(ddl)+';')
    def compare(name,sql):
        return check(name,sql,db.execute(sql).fetchall(),folder)
    res={'empty':compare('empty','select count(*) from edge_a')}
    rows=[(0 if i<4096 else i, '0.01') for i in range(8193)]
    f=folder/'a.tbl'
    f.write_text(''.join('%d|%s|\n'%r for r in rows))
    send('load edge_a "'+str(f)+'" <field_delimiter> = "|";')
    db.execute("insert into edge_a select k,v from read_csv('"+str(f)+"',delim='|',header=false,columns={'k':'INTEGER','v':'DECIMAL(15,2)','e':'VARCHAR'}) t")
    more=['insert into edge_a values (NULL, 9999999999999.99)','insert into edge_b values (NULL)',
          'insert into edge_b values (0)','insert into edge_b values (0)','insert into edge_b values (8192)']
    for stmt in more:db.execute(stmt)
    extra=folder/'nullable.tbl'
    extra.write_text('null|9999999999999.99|\n')
    right=folder/'b.tbl'
    right.write_text('null|\n0|\n0|\n8192|\n')
    send('load edge_a "'+str(extra)+'" <field_delimiter> = "|";')
    send('load edge_b "'+str(right)+'" <field_delimiter> = "|";')
    for name,sql in {
      'loaded_null': 'select count(*) from edge_a where k is null',
      'nulls':'select count(*) from edge_a a join edge_b b on a.k=b.k where a.k is null',
      'duplicates':'select count(*) from edge_a a join edge_b b on a.k=b.k',
      'skew':'select k,count(*) from edge_a group by k order by count(*) desc limit 1',
      'rare':'select count(*) from edge_a where k=8192',
      'dense':'select count(*) from edge_a where k>=0',
      'distinct':'select count(distinct k) from edge_a',
      'tail':'select count(*),sum(v) from edge_a where k is not null',
      'decimal':'select min(v),max(v) from edge_a',
      'anti':'select count(*) from edge_a a where not exists (select 1 from edge_b b where b.k=a.k)'
    }.items():res[name]=compare(name,sql)
    db.close()
    return res
for g in ('R0','R3'):
    os.environ.update(SE_TOP1=str(int(g=='R3')),SE_TOP2=str(int(g=='R3')),
                      SE_WORKERS=str(se.THREADS),SE_PARTITIONS=str(se.PARTITIONS),SE_BUDGET_MB=str(int(c.SCALE)*3072))
    folder=out/g
    folder.mkdir()
    try:
        counts=se.start(str(data),str(folder/'node.log'))
        for q in ('09','10','18','01','02','03','05','06','07','08','13','16','17','20','21','22'):
            sql=(Path(c.QUERIES)/('q'+q+'.sql')).read_text().strip().rstrip(';')
            rc,raw,_,stages,trace=ab_scale.run_with_stages(sql,1800,'/optimiser_trace\n/hash_join_trace\n','Optimised pipeline|hash join:|End of optimised pipeline')
            lines=Path(se.ENGINE_LOG).read_text(errors='replace')
            segment=lines.rsplit('Optimised pipeline',1)[-1].split('End of optimised pipeline',1)[0]
            if 'Optimised pipeline' in lines and sql.splitlines()[0] in lines.rsplit('<stmt> = ',1)[-1]:
                (folder/(q+'.plan')).write_text(segment)
            ok=not rc and not se.error_of(raw) and bag(se.parse_rows(raw))==bag(json.loads((reference/'DuckDB'/('q'+q+'.json')).read_text()))
            (folder/(q+'.json')).write_text(json.dumps(dict(stages=stages,trace=trace,exact=ok,rc=rc)))
            print(g,q,len(stages),ok,flush=True)
            if not se.alive():raise RuntimeError('engine exited')
        (folder/'edges.json').write_text(json.dumps(edge(folder)))
    finally:
        se.stop()
        if Path(se.ENGINE_LOG).exists():shutil.copy(se.ENGINE_LOG,folder/'se.log')

#!/usr/bin/env python3
"""Standalone, single-node SQL validation. Use a dedicated Linux test account."""
import argparse, os, sys, json, time, subprocess as sp, shutil, resource, glob
from pathlib import Path
from decimal import Decimal
from collections import Counter
here=Path(__file__).resolve().parent
sys.path.insert(0,str(here.parent/'tpch_sf1_correctness/scripts'))
p=argparse.ArgumentParser()
p.add_argument('sf',type=int,choices=[1,5,10,30,100])
p.add_argument('data',type=Path)
p.add_argument('out',type=Path)
p.add_argument('--rounds',type=int,default=3)
p.add_argument('--threads',type=int,default=6)
p.add_argument('--partitions',type=int,default=4)
p.add_argument('--gb',type=int)
p.add_argument('--queries',default=','.join('%02d'%q for q in range(1,23)))
p.add_argument('--groups',default='DuckDB,R0,R1,R2,R3')
a=p.parse_args()
gb=a.gb or max(6,3*a.sf)
out=a.out.resolve()
data=a.data.resolve()
out.mkdir(parents=True,exist_ok=True)
if min(a.threads,a.partitions,gb,a.rounds)<1: sys.exit('Invalid limits')
if sp.run(['pgrep','-x','rapidsse']).returncode==0 or glob.glob('/dev/shm/SE_*'):
    sys.exit('Use an idle dedicated machine: found RapidsSE or shared memory')
avail=int(next(x.split()[1] for x in open('/proc/meminfo') if x.startswith('MemAvailable:')))/1048576
if avail < gb*1.25+2 or shutil.disk_usage('/dev/shm').free < gb*1024**3:
    sys.exit('Insufficient available RAM or /dev/shm for this scale')
os.environ.update(TPCH_SCALE=str(a.sf),TPCH_SE_THREADS=str(a.threads),TPCH_SE_PARTITIONS=str(a.partitions),
                  TPCH_SE_SIZE=str(gb)+'GB',TPCH_SE_NODES='1',SE_WORKERS=str(a.threads),
                  SE_PARTITIONS=str(a.partitions),SE_BUDGET_MB=str(gb*1024))
import common as c, run_reference as ref, run_rapidsse as se, phase_times, duckdb, prepare_sf1
qs=a.queries.split(',')
assert set(qs)<=set(c.QIDS)
order=json.load(open(Path(c.QUERIES)/'order_by.json'))
if a.sf==1 and not prepare_sf1.check(str(data),quiet=True)[0]: sys.exit('SF1 checksum failure')
files={t:c.sha256(data/(t+'.tbl')) for t in c.SF1_ROWS}
manifest={'sf':a.sf,'files':files,'threads':a.threads,'partitions':a.partitions,'gb':gb,
          'commit':c.git_commit(),'binary':c.sha256(Path(c.REPO)/'bin/rapidsse'),'duckdb':duckdb.__version__,
          'virtualization':sp.getoutput('systemd-detect-virt'),'sql':{q:c.sha256(Path(c.QUERIES)/('q'+q+'.sql')) for q in qs}}
mf=out/'manifest.json'
if mf.exists() and json.loads(mf.read_text())!=manifest: sys.exit('Different input or build')
mf.write_text(json.dumps(manifest,indent=2))
def counters(pid):
    d=Path('/proc')/str(pid)
    fields=(d/'stat').read_text().split()
    return dict(minflt=int(fields[9]),majflt=int(fields[11]),ticks=int(fields[13])+int(fields[14]),
                hwm_kb=int(next(x.split()[1] for x in (d/'status').read_text().splitlines() if x.startswith('VmHWM:'))),
                **{k:int(v) for k,v in (x.split(':') for x in (d/'io').read_text().splitlines()) if k in ('read_bytes','write_bytes')})
def emit(r):
    with (out/'events.jsonl').open('a') as f: print(json.dumps(r),file=f)
    print(r['group'],r['q'],r['round'],r['ok'],r.get('ms'),r.get('why','')[:80],flush=True)
for group in a.groups.split(','):
    dest=out/group
    dest.mkdir(exist_ok=False)
    duck=group=='DuckDB'
    if not duck and group not in ('R0','R1','R2','R3'): sys.exit('unknown group')
    os.environ.update(SE_TOP1=str(int(group in ('R1','R3'))),SE_TOP2=str(int(group in ('R2','R3'))))
    try:
        if duck:
            db=duckdb.connect(config={'threads':a.threads,'memory_limit':str(gb)+'GB'})
            for t,ddl,insert in ref.load_statements(str(data)):
                db.execute(ddl)
                db.execute(insert)
            counts={t:db.execute('select count(*) from '+t).fetchone()[0] for t in files}
            (out/'counts.json').write_text(json.dumps(counts))
            pid=os.getpid()
        else:
            counts=se.start(str(data),str(dest/'node.log'))
            if se.LOADS[-1].get("errors") or se.LOADS[-1].get("error"): raise RuntimeError("load failure")
            want=json.loads((out/'counts.json').read_text())
            for t,n in counts.items():
                if n!=want[t] and not (t in c.REPLICATED and n==want[t]*a.partitions):
                    raise RuntimeError((t,n,want[t]))
            pid=int(sp.check_output(['pgrep','-x','rapidsse']))
            env=(Path('/proc')/str(pid)/'environ').read_bytes().split(b'\0')
            for k in ('SE_TOP1','SE_TOP2'):
                assert (k+'='+os.environ[k]).encode() in env
        for q in qs:
            stmt=(Path(c.QUERIES)/('q'+q+'.sql')).read_text().strip().rstrip(';')
            oracle=out/'DuckDB'/('q'+q+'.json')
            for i in range(a.rounds+1):
                r=dict(group=group,q=q,round=i,cache='warm' if i else 'first-after-load',sf=a.sf)
                before=counters(pid)
                start=time.perf_counter()
                if duck:
                    rows=db.execute(ref.query_sql(q)).fetchall()
                    r['ms']=(time.perf_counter()-start)*1000
                    rows=[[None if v is None else str(v) for v in row] for row in rows]
                    if not i: oracle.write_text(json.dumps(rows))
                else:
                    n0=sum(1 for _ in open(se.ENGINE_LOG,errors='replace')) if Path(se.ENGINE_LOG).exists() else 0
                    rc,raw,wall=se.shell('/phaseTimes\n'+stmt+';',3600)
                    (dest/('q%s-%s.txt'%(q,i))).write_text(raw)
                    if rc or se.error_of(raw) or not se.alive():
                        emit(dict(r,ok=False,why=raw[-500:]))
                        if not se.alive(): raise RuntimeError('engine exited')
                        break
                    rows=se.parse_rows(raw)
                    time.sleep(.3)
                    ph=phase_times.phases(phase_times.marks_since(n0),wall*1000)
                    r.update(phases=ph,ms=ph['wall']-ph['client'] if ph else None)
                after=counters(pid)
                r.update({k:v-before[k] if k!='hwm_kb' else v for k,v in after.items()})
                r['rows']=len(rows)
                expected=json.loads(oracle.read_text())
                r['ok'],r['why']=c.compare(rows,expected,order.get(q),Decimal('0'))
                if not r['ok']: r['suite_001']=c.compare(rows,expected,order.get(q),Decimal('0.01'))[0]
                if not duck:
                    canonical=lambda rs:Counter(tuple(map(c.norm,row)) for row in rs)
                    r['exact']=r['ok'] and canonical(rows)==canonical(expected)
                emit(r)
    finally:
        if duck: db.close()
        else:
            se.stop()
            if Path(se.ENGINE_LOG).exists(): shutil.copy(se.ENGINE_LOG,dest/'se.log')

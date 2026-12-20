#!/usr/bin/env python3
"""Staged SQL screening. Never promote a kernel-only win or a partial query run."""
from pathlib import Path
import sys, argparse, json, subprocess as sp, os, statistics as st, platform, math
p=argparse.ArgumentParser()
p.add_argument('sf',type=int)
p.add_argument('data')
p.add_argument('out',type=Path)
p.add_argument('--physical',type=int,required=True)
p.add_argument('--screen-only',action='store_true')
a=p.parse_args()
a.out.mkdir(parents=True,exist_ok=False)
base=max(6,3*a.sf)
flags=Path('/proc/cpuinfo').read_text().split('flags',1)[-1].splitlines()[0].split()
grid=dict(SE_BATCH=[256,512,1024,2048,4096,8192],SE_SIMD=[0,1] if 'avx2' in flags else [0],
          SE_HASH_LOAD=[.5,.65,.75,.85],SE_PREFETCH=[0,2,4,8,16],SE_FILTER=[0,1,2],
          partitions=[1,2,4,8,16,32],threads=sorted(set(i for i in (1,2,4,8,a.physical) if i<=len(os.sched_getaffinity(0)))),
          gb=[base,base+1,base+2])
# partitions controls the entire engine, not independent hash fanout.
profile=dict(machine=platform.node(),cpu=sp.getoutput("lscpu | grep 'Model name'"),sf=a.sf,
             default={'SE_TOP1':0,'SE_TOP2':0},selected=None,grid=grid)
def save():
    (a.out/'policy.json').write_text(json.dumps(profile,indent=2))
save()
serial=0
def trial(settings,full=False):
    global serial
    serial+=1
    d=a.out/str(serial)
    args=[sys.executable,str(Path(__file__).with_name('run.py')),str(a.sf),a.data,str(d),
          '--threads',str(settings.get('threads',a.physical)),'--gb',str(settings.get('gb',base)),
          '--partitions',str(settings.get('partitions',4))]
    if not full: args+=['--queries','03,09,18','--groups','DuckDB,R3','--rounds','3']
    else: args+=['--rounds','5']
    env=dict(os.environ,**{k:str(v) for k,v in settings.items() if k.startswith('SE_')})
    with (a.out/(str(serial)+'.log')).open('w') as log:
        rc=sp.call(args,env=env,stdout=log,stderr=sp.STDOUT)
    score=None
    rows=list(map(json.loads,(d/'events.jsonl').read_text().splitlines())) if (d/'events.jsonl').exists() else []
    if not rc and len(rows)==(660 if full else 24) and all(r['ok'] and r.get('exact',r['group']=='DuckDB') and r.get('ms') for r in rows):
        def times(g,q):
            return [r['ms'] for r in rows if r['group']==g and r['q']==q and r['round']]
        score=sum(st.median(times('R3',q)) for q in set(r['q'] for r in rows))
        if full:
            totals=lambda g:[sum(r['ms'] for r in rows if r['group']==g and r['round']==i) for i in range(1,6)]
            peak=lambda g:max(r['hwm_kb'] for r in rows if r['group']==g)
            # Five paired improvements, one-sided sign probability 1/32.
            if any(peak(g)>peak('R0')*1.05 or any(x>y*limit for x,y in zip(totals(g),totals('R0')))
                   or any(st.median(times(g,q))>st.median(times('R0',q))*1.15 for q in set(r['q'] for r in rows))
                   for g,limit in [('R1',.95),('R2',.95),('R3',.90)]):
                score=None
    with (a.out/'trials.jsonl').open('a') as f:
        print(json.dumps(dict(id=serial,settings=settings,score=score,full=full,rc=rc)),file=f)
    return score
initial=trial({})
best={}
for k,values in grid.items():
    results=[(trial({k:v}),v) for v in values]
    viable=[(s,v) for s,v in results if s and initial and s<initial]
    if viable: best[k]=min(viable)[1]
if a.screen_only or not initial: sys.exit(0)
combined=trial(best)
if not combined: sys.exit(0)
for k in ('SE_BATCH','SE_PREFETCH','SE_HASH_LOAD'):
    if k not in best: continue
    i=grid[k].index(best[k])
    for v in grid[k][max(0,i-1):i+2]:
        if v==best[k]: continue
        config=dict(best,**{k:v})
        score=trial(config)
        if score and score<combined: best,combined=config,score
if trial(best,True) and trial(best,True) and sp.call(['systemd-detect-virt','--quiet'])==1:
    profile['selected']=dict(best,SE_TOP1=1,SE_TOP2=1)
    save()

#!/usr/bin/env python3
"""Where the time of a query goes, stage by stage.

  stage_times.py 09 10          (query numbers; TPCH_SE_NODES, TPCH_SE_PARTITIONS as for the suite)

For each query: the engine time, and for every stage of its optimised pipeline the handler time
summed over the partitions (job tag /stageTimes), the rows it handled, how the rows reached it
(unicast, hashcast, broadcast) and its operators. OUT names a JSON file with the same numbers.
DATA is the directory of the .tbl files. It is how the broadcasts in front of the joins of
lineitem and orders were found (doc/design/stream-join.md)."""
import sys,os,re,time,collections
import run_rapidsse as se, common as c, phase_times
se.start_nodes('/tmp/c2/node.log')
se.shell(open(os.path.join(c.SUITE,'schema.sql')).read().replace('${DATA}',os.environ.get('DATA', c.DATA if hasattr(c,'DATA') else os.path.join(c.SUITE,'data'))),5400)
def logs_len():
    return [int(se.on_node(i,'cat %s/se.log 2>/dev/null | wc -l'%se.node_dir(i),capture_output=True).stdout.strip() or 0) for i in range(se.NODES)]
def logs_from(n0):
    out=[]
    for i in range(se.NODES):
        out+= se.on_node(i,'tail -n +%d %s/se.log 2>/dev/null | grep -a "stageTime "'%(n0[i]+1,se.node_dir(i)),capture_output=True).stdout.splitlines()
    return out
res={}
def plan(sql):
    n0=sum(1 for _ in open(se.ENGINE_LOG,errors='replace'))
    se.shell('/optimiser_trace\n'+sql+';',300); time.sleep(0.5)
    t=[re.sub(r'^\[[^\]]*\]\s?','',l) for l in open(se.ENGINE_LOG,errors='replace').read().split('\n')[n0:]]
    idx=[i for i,l in enumerate(t) if 'Optimised pipeline:' in l]
    if not idx: return {}
    d={}; cur=None; prevcast=''
    for l in t[idx[-1]:idx[-1]+600]:
        m=re.search(r'stage (S\d+) on ([a-z ]+)',l)
        if m: cur=m.group(1); d[cur]=[m.group(2).strip(),prevcast or 'unicast',[]]; prevcast=''; continue
        if cur is None: continue
        m=re.search(r'(Scan|IndexJoin|SemiJoin|AntiJoin|KeyExists|KeyNotExists|GbyAgg|OrdAgg|Sort|Top|IndexScan|CrossJoin)\s+(\w+)?',l)
        if m and (l.strip().startswith('//|') or l.strip().startswith('//  ') or l.strip().startswith('Scan') or l.strip().startswith('|')):
            d[cur][2].append(m.group(1)+((' '+m.group(2)) if m.group(1) in('Scan','IndexJoin','IndexScan','CrossJoin','KeyExists','KeyNotExists') and m.group(2) else ''))
        m=re.search(r'\| next\s+(\w+)?',l)
        if m: prevcast=m.group(1) or 'unicast'
        if l.strip()=='end': break
    return d
import json
allq={}
for q in sys.argv[1:]:
    sql=open(os.path.join(c.QUERIES,'q%s.sql'%q)).read().strip().rstrip(';')
    se.shell(sql+';',300); se.shell(sql+';',300)          # warm
    n0=logs_len(); t0=time.time()
    ph={}; ms=se.engine_time(sql,300,ph)
    n1=logs_len()
    n0=logs_len(); se.shell('/stageTimes\n'+sql+';',300); time.sleep(0.6)
    st=collections.OrderedDict()
    for l in logs_from(n0):
        m=re.search(r'stageTime (\S+) (\d+) us calls (\d+) rows (\d+)',l)
        if m:
            d=st.setdefault(m.group(1),[0,0,0,0]); d[0]+=int(m.group(2)); d[1]+=int(m.group(3)); d[2]+=int(m.group(4)); d[3]+=1
    tot=sum(v[0] for v in st.values())/1000
    pl=plan(sql)
    print('== Q%s engine %s ms (execute %s); stage handler time summed over partitions %.0f ms'%(q,ms,ph.get('execute'),tot))
    allq[q]={'engine':ms,'stages':{k:{'ms':v[0]/1000,'rows':v[2],'on':pl.get(k,['','',[]])[0],'cast_in':pl.get(k,['','',[]])[1],'ops':pl.get(k,['','',[]])[2]} for k,v in st.items()}}
    for k in sorted(st): 
        v=st[k]; p=pl.get(k,['','',[]]); print('   %-4s %7.1f ms %5.1f%% rows %9d  in:%-9s %s'%(k,v[0]/1000,100*v[0]/1000/tot if tot else 0,v[2],p[1],', '.join(p[2])))
json.dump(allq,open(os.environ.get('OUT','stage_times.json'),'w'))
se.stop()

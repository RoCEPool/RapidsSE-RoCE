#!/usr/bin/env python3
"""Re-read raw outputs, independent of the repository comparison tolerance."""
import sys,json,collections,statistics,math
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tpch_sf1_correctness/scripts'))
import common as c, run_rapidsse as se
def multiset(rows):
    return collections.Counter(tuple(map(c.norm,row)) for row in rows)
for d in map(Path,sys.argv[1:]):
    records=list(map(json.loads,(d/'events.jsonl').read_text().splitlines()))
    for r in records:
        q,g,i=r['q'],r['group'],r['round']
        if g=='DuckDB': continue
        raw=(d/g/('q%s-%s.txt'%(q,i))).read_text()
        rows=multiset(se.parse_rows(raw))
        r['exact']=r['ok'] and rows==multiset(json.loads((d/'DuckDB'/('q'+q+'.json')).read_text()))
        r['vs_r0']=rows==multiset(se.parse_rows((d/'R0'/('q%s-%s.txt'%(q,i))).read_text()))
    (d/'audit.json').write_text(json.dumps(records))
    for g in ['DuckDB','R0','R1','R2','R3']:
        subset=[r for r in records if r['group']==g]
        sets=lambda k:sorted(set(r['q'] for r in subset if not r.get(k,True)))
        print(d,g,len(subset),'exact failures',sets('exact'),'vs R0',sets('vs_r0'),'suite failures',sets('suite_001'))

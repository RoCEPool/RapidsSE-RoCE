"""One trusted local dashboard per server-side scope."""
import argparse,json,os,time,threading,tempfile,math,random
from pathlib import Path
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
from .observer import ROOT,jdbc
from .metadata import SqliteConnection
from .service import IdentityScope
from .se_events import EventWriter
from .run_tags import observe_run
from concurrent.futures import ThreadPoolExecutor

# Rows fetched per query. One query normally covers the whole window: on RapidsSE every new
# statement text is compiled (about 0.2 s), so splitting the window into many queries is what costs.
PAGE=int(os.getenv('RAMF_FLEET_PAGE_ROWS','20000'))

def read(db,tenant,user,roster,now):
    start=time.monotonic()
    if PAGE<1:raise ValueError('RAMF_FLEET_PAGE_ROWS must be positive')
    visible={u:agents for u,agents in roster.items() if user is None or u==user}
    if not visible or not tenant: raise ValueError("No authorized scope")
    sql="""SELECT user_id,agent_id,event_id,event_type,created_at_ns,payload_json,memory_space_id
    FROM am_outbox_event WHERE tenant_id=? AND event_type<>?"""
    args=(tenant,'LLM_CALL')
    if user is not None:
        sql+=" AND user_id=?"
        args+=(user,)
    sql+=" AND created_at_ns>=? AND created_at_ns<? ORDER BY created_at_ns DESC,event_id DESC LIMIT "+str(PAGE+1)
    data=[];seen=set();partial=False;queries=0;unknown=set()
    def page(lo,hi):
        nonlocal partial,queries
        if queries>=96:
            partial=True
            return
        queries+=1
        rows=db.query(sql,args+(lo,hi))
        if len(rows)>PAGE:
            if hi-lo>1:
                mid=(lo+hi)//2
                page(mid,hi);page(lo,mid)
                return
            partial=True
        for u,a,e,k,t,p,s in rows:
            if (u,a,e) in seen:continue
            seen.add((u,a,e))
            if u not in visible or a not in visible[u]:
                unknown.add((u,a))
                if user is not None and u!=user: continue
                visible.setdefault(u,[])
            try:obj=json.loads(p)
            except (ValueError,TypeError):obj={}
            if not isinstance(obj,dict):obj={}
            tag=obj.get('_ramf_run',{})
            if not isinstance(tag,dict):tag={}
            def val(key):
                v=tag.get(key)
                return v[:253] if isinstance(v,str) else ''
            def number(key):
                n=obj.get(key)
                return n if type(n)==int and n>=0 else None
            stamps=[number(k) for k in ('ssd_read_at_ns','dram_ready_at_ns','hbm_commit_at_ns','consumed_at_ns')]
            spans=[round((b-a)/1e6,3) for a,b in zip(stamps,stamps[1:])] if k=='GPU_CONSUMED' and None not in stamps and stamps==sorted(stamps) else None
            data.append([int(t)//1000000,u,a,k,val('run'),val('namespace'),val('pod'),val('uid'),s,number('byte_count'),number('selected_tokens'),spans,obj.get('deadline_met') if type(obj.get('deadline_met'))==bool else None])
    page(now-300_000_000_000,now+1)
    return dict(roster=visible,events=sorted(data,key=lambda r:r[0]),now=now//1000000,
                partial=partial,extra=len(unknown),queries=queries,ms=round((time.monotonic()-start)*1000,1))

def fixture(db,roster):
    db.execute((ROOT/'sql/003_se_observer.sql').read_text())
    ids=[(u,a) for u,agents in roster.items() for a in agents]
    barrier=threading.Barrier(len(ids),timeout=30)
    writer=EventWriter(db)
    def run(pair):
        i,(u,a)=pair
        try:
            with observe_run(writer,IdentityScope("lab",u,a,"dev"),run_id=f"R-{i:03}-live",namespace="ns-"+u,pod=u+"-"+a,uid=f"pod-{i:03}"):
                barrier.wait()
                time.sleep(.1+(i*47%101)/100)
                if i%37==0:raise ArithmeticError()
        except ArithmeticError:pass
    with ThreadPoolExecutor(len(ids)) as pool:list(pool.map(run,enumerate(ids)))
    rows=db.query("SELECT event_type,created_at_ns FROM am_outbox_event")
    first=min(t for k,t in rows)
    assert max(t for k,t in rows if k=='RUN_STARTED')<min(t for k,t in rows if k!='RUN_STARTED')
    print('Concurrent lifecycle test:',len(ids),'overlapping calls,',len(rows),'events',flush=True)
    rng=random.Random(852)
    db.execute("BEGIN")
    for i,(u,a) in enumerate(ids):
        for n in range(6):
            t=first-int((35+42*n+rng.random()*38)*1e9)
            tag=dict(run=f'R-{i:03}-{n}',namespace='ns-'+u,pod=u+'-'+a,uid=f'pod-{i:03}')
            failed=rng.random()<.035
            for j,k in enumerate(['RUN_STARTED','MEMORY_COMMITTED','CONTEXT_PACK_READY','KV_READY','DELIVERY_READY','GPU_CONSUMED','RUN_FAILED' if failed else 'RUN_SUCCEEDED']):
                if failed and j in (4,5):continue
                payload={'_ramf_run':tag}
                if j==2:payload['selected_tokens']=rng.randint(200,4200)
                if j==5:
                    payload.update(byte_count=rng.randint(1,24)*1048576,ssd_read_at_ns=t,dram_ready_at_ns=t+(i%10+1)*1000000,hbm_commit_at_ns=t+(i%10+2+i%5)*1000000,consumed_at_ns=t+(i%10+3+i%5+i%3)*1000000,deadline_met=i%43!=0)
                db.execute("INSERT INTO am_outbox_event VALUES (?,?,?,?,?,?,?,?,?,?,?,?)",
                   (f'{i}-{n}-{j}','lab',u,a,'dev','RUN',tag['run'],k,json.dumps(payload),'PENDING',t+j*100000000+rng.randrange(95000000),None))
    # sample model calls for the /llm page: invented numbers under a model name that says so
    for i,(u,a) in enumerate(ids):
        for n in range(rng.randint(2,7)):
            t=first-int(rng.random()*290e9)
            fail=rng.random()<.03;stream=rng.random()<.6
            pin=rng.randint(300,6000);pout=0 if fail else rng.randint(20,900);ttfb=round(rng.uniform(80,900),1)
            call=dict(provider='local',model='qwen-sample' if i%3 else 'deepseek-sample',stream=stream,status=500 if fail else 200,ok=not fail,first_byte_ms=ttfb,
                      latency_ms=round(ttfb+pout*rng.uniform(18,45),1),request_bytes=pin*4,response_bytes=pout*4,_ramf_run=dict(run=f'R-{i:03}-{n%6}',namespace='ns-'+u,pod=u+'-'+a,uid=f'pod-{i:03}'))
            if fail:call['error']='http_500'
            else:call.update(prompt_tokens=pin,completion_tokens=pout,total_tokens=pin+pout,cached_tokens=pin*rng.randint(0,8)//10,finish_reason='stop')
            db.execute("INSERT INTO am_outbox_event VALUES (?,?,?,?,?,?,?,?,?,?,?,?)",(f'L{i}-{n}','lab',u,a,'dev','LLM',call['_ramf_run']['run'],'LLM_CALL',json.dumps(call),'PENDING',t,None))
    db.execute('COMMIT')
    db.execute('CREATE INDEX fixture_idx ON am_outbox_event(tenant_id,created_at_ns)')
    return first

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('mode',choices=['demo','jdbc'])
    ap.add_argument('--admin',action='store_true')
    ap.add_argument('--port',type=int,default=8792)
    ap.add_argument('--export',action='store_true')
    opt=ap.parse_args()
    demo=opt.mode=='demo'
    roster=json.loads(Path(os.getenv('RAMF_ROSTER',ROOT/'fleet.json')).read_text())
    if not all(isinstance(x,list) and x and len(set(x))==len(x) for x in roster.values()):raise ValueError('Invalid roster')
    user=None if opt.admin else os.environ['RAMF_USER_ID']
    tenant='lab' if demo else os.environ['RAMF_TENANT_ID']
    html=(ROOT/'fleet.html').read_text()
    if opt.export and not demo:raise ValueError("Only fixture export")
    if demo:
        tmp=tempfile.TemporaryDirectory()
        db=SqliteConnection(Path(tmp.name)/'lab.db')
        # Synthetic identities exist only in this temporary test DB.
        from unittest.mock import patch
        with patch.dict(os.environ,{k:"" for k in ("RAMF_USER_ID","RAMF_AGENT_ID","RAMF_TENANT_ID","RAMF_MEMORY_ID")}):
            first=fixture(db,roster)
        snapshot=read(db,tenant,user,roster,time.time_ns())
        snapshot.update(first=first//1000000,mode='Demo replay',admin=opt.admin)
        if opt.export:
            Path('RapidsAgent_250.html').write_text(html.replace('/*DATA*/null',json.dumps(snapshot,ensure_ascii=False).replace('<',r'\u003c')))
            return
    else:
        db=jdbc()
    from . import insight
    scope=insight.Scope(db,tenant,user,roster,clock=(lambda:first+10**9) if demo else time.time_ns)
    llm_page=(ROOT/'llm.html').read_text()
    llm_cache={}
    def llm(minutes):
        with lock:
            hit=llm_cache.get(minutes)
            if not hit or time.monotonic()>=hit[0]:
                info=json.loads(insight.call(scope,'model_usage',{'minutes':minutes}))
                info.update(mode='Demo replay (sample data)' if demo else 'JDBC',admin=opt.admin)
                hit=llm_cache[minutes]=(time.monotonic()+5,json.dumps(info,ensure_ascii=False).encode())
            return hit[1]
    cache=[0,None]
    lock=threading.Lock()
    def feed():
        with lock:
            if time.monotonic()>=cache[0]:
                info=snapshot if demo else dict(read(db,tenant,user,roster,time.time_ns()),mode='JDBC',admin=opt.admin)
                cache[:]=[time.monotonic()+5,json.dumps(info).encode()]
            return cache[1]
    class Handler(BaseHTTPRequestHandler):
        def log_message(self,*a):pass
        def do_GET(self):
            if self.headers.get('Host') not in [f'{h}:{opt.port}' for h in ('localhost','127.0.0.1')]:return self.send_error(403)
            if self.path=='/':body=html.encode();typ='text/html'
            elif self.path=='/fleet':
                try:body=feed();typ='application/json'
                except Exception:return self.send_error(503)
            elif self.path=='/llm':body=llm_page.encode();typ='text/html'
            elif self.path in ('/llm.json?minutes=5','/llm.json?minutes=15','/llm.json?minutes=60','/llm.json'):
                try:body=llm(int(self.path.partition('=')[2] or 5));typ='application/json'
                except Exception:return self.send_error(503)
            else:return self.send_error(404)
            self.send_response(200)
            self.send_header('Content-Type',typ+'; charset=utf-8')
            self.send_header('Cache-Control','no-store')
            self.send_header('X-Frame-Options','DENY')
            self.send_header('Content-Length',str(len(body)))
            self.end_headers();self.wfile.write(body)
    feed()
    print('http://127.0.0.1:'+str(opt.port),flush=True)
    ThreadingHTTPServer(('127.0.0.1',opt.port),Handler).serve_forever()

if __name__=='__main__':main()

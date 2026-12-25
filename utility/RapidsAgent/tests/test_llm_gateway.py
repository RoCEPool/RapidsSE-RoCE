import http.client,json,tempfile,threading,time,unittest
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
from pathlib import Path
from agent_memory import insight,llm_gateway
from agent_memory.fleet import ROOT,SqliteConnection,read
from agent_memory.se_events import EventWriter

USAGE={'prompt_tokens':120,'completion_tokens':30,'total_tokens':150,'prompt_tokens_details':{'cached_tokens':100},'completion_tokens_details':{'reasoning_tokens':7}}
SECRET='the launch code is 0000'

class Provider:
    """Stands in for a provider: answers /chat/completions the OpenAI way, plain or streamed, and keeps what it was sent."""
    def __init__(self):
        self.seen=[];self.mode='ok';self.delay=0;self.inflight=0;self.peak=0;self.gate=threading.Lock()
        me=self
        class H(BaseHTTPRequestHandler):
            protocol_version='HTTP/1.1'
            def log_message(self,*a):pass
            def setup(self):
                super().setup();self.request.setsockopt(6,1,1)          # TCP_NODELAY, as a real provider's front end
            def do_GET(self):
                d=b'{"data":[{"id":"m1"}]}';self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(d)));self.end_headers();self.wfile.write(d)
            def do_POST(self):
                raw=self.rfile.read(int(self.headers['Content-Length']))
                try:body=json.loads(raw)
                except ValueError:body=None
                me.seen.append((self.path,dict(self.headers),body))
                with me.gate:me.inflight+=1;me.peak=max(me.peak,me.inflight)
                time.sleep(me.delay)
                with me.gate:me.inflight-=1
                if me.mode!='ok':
                    d=json.dumps({'error':{'message':'Incorrect API key','type':'auth'}}).encode()
                    self.send_response(int(me.mode));self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(d)));self.end_headers();self.wfile.write(d);return
                if isinstance(body,dict) and body.get('stream'):
                    self.send_response(200);self.send_header('Content-Type','text/event-stream');self.send_header('Transfer-Encoding','chunked');self.end_headers()
                    chunks=[{'id':'c','model':'qwen-plus-2026','choices':[{'index':0,'delta':{'role':'assistant','content':SECRET[:8]}}]},
                            {'id':'c','model':'qwen-plus-2026','choices':[{'index':0,'delta':{'tool_calls':[{'index':0,'id':'call_1','function':{'name':'f','arguments':'{"a"'}}]}}]},
                            {'id':'c','model':'qwen-plus-2026','choices':[{'index':0,'delta':{'tool_calls':[{'index':0,'function':{'arguments':':1}'}}]}}]},
                            {'id':'c','model':'qwen-plus-2026','choices':[{'index':0,'delta':{},'finish_reason':'tool_calls'}]}]
                    if (body.get('stream_options') or {}).get('include_usage'):chunks.append({'id':'c','model':'qwen-plus-2026','choices':[],'usage':USAGE})
                    for c in chunks+['[DONE]']:
                        line=('data: '+(c if isinstance(c,str) else json.dumps(c))+'\n\n').encode()
                        self.wfile.write(b'%x\r\n'%len(line)+line+b'\r\n');self.wfile.flush();time.sleep(.01)
                    self.wfile.write(b'0\r\n\r\n');return
                d=json.dumps({'id':'c','model':'deepseek-flash','choices':[{'index':0,'message':{'role':'assistant','content':SECRET},'finish_reason':'stop'}],
                              'usage':{'prompt_tokens':50,'completion_tokens':10,'total_tokens':60,'prompt_cache_hit_tokens':40}}).encode()
                self.send_response(200);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(d)));self.end_headers();self.wfile.write(d)
        self.srv=ThreadingHTTPServer(('127.0.0.1',0),H);self.srv.daemon_threads=True
        threading.Thread(target=self.srv.serve_forever,daemon=True).start()
        self.base='http://127.0.0.1:%d/compat/v1'%self.srv.server_address[1]
    def close(self):self.srv.shutdown();self.srv.server_close()

class Case(unittest.TestCase):
    agent='Plan'
    def setUp(self):
        tmp=tempfile.TemporaryDirectory();self.addCleanup(tmp.cleanup)
        self.db=SqliteConnection(Path(tmp.name)/'t');self.addCleanup(self.db.close)
        self.db.execute((ROOT/'sql/003_se_observer.sql').read_text())
        self.up=Provider();self.addCleanup(self.up.close)
        self.logs=[]
        self.gw=llm_gateway.Gateway(EventWriter(self.db),'lab','U01','dev',self.agent,['Plan','Code'],dict(pod='u01-plan',namespace='ns-u01',uid='p1'),
            {'qwen':llm_gateway.Upstream('qwen',self.up.base,''),'deepseek':llm_gateway.Upstream('deepseek',self.up.base,'sk-from-gateway')},log=self.logs.append)
        self.srv=llm_gateway.serve(self.gw,'127.0.0.1',0)
        threading.Thread(target=self.srv.serve_forever,daemon=True).start()
        self.addCleanup(self.srv.server_close);self.addCleanup(self.srv.shutdown)
        self.port=self.srv.server_address[1];self.expected=0;self.count=threading.Lock()
    def post(self,path,body,headers=None,raw=False):
        if path.endswith('/v1/chat/completions') and path.split('/')[1] in self.gw.providers and (self.gw.agent or (headers or {}).get('x-ramf-agent') in self.gw.agents):
            with self.count:self.expected+=1
        c=http.client.HTTPConnection('127.0.0.1',self.port,timeout=20)
        data=body if isinstance(body,bytes) else json.dumps(body).encode()
        c.request('POST',path,data,dict({'Content-Type':'application/json'},**(headers or {})))
        r=c.getresponse();out=r.read();c.close()
        return r.status,r.getheader('Content-Type'),out if raw else json.loads(out)
    def settle(self):
        # the gateway answers the agent first and records afterwards
        end=time.monotonic()+5
        while self.gw.stats['calls']<self.expected and time.monotonic()<end:time.sleep(.005)
    def rows(self):
        self.settle()
        return [(a,k,json.loads(p)) for a,k,p in self.db.query('SELECT agent_id,event_type,payload_json FROM am_outbox_event ORDER BY created_at_ns')]

class Recording(Case):
    def test_a_plain_call_passes_through_and_is_recorded_without_its_text(self):
        body={'model':'deepseek-flash','messages':[{'role':'user','content':SECRET}]}
        status,_,reply=self.post('/deepseek/v1/chat/completions',body,{'Authorization':'Bearer sk-agent-own','x-ramf-run-id':'R-7','x-ramf-agent':'Code'})
        self.assertEqual((status,reply['choices'][0]['message']['content']),(200,SECRET))
        path,headers,got=self.up.seen[0]
        self.assertEqual((path,got,headers['Authorization']),('/compat/v1/chat/completions',body,'Bearer sk-agent-own'))
        self.assertNotIn('x-ramf-run-id',{k.lower() for k in headers})
        (agent,kind,p),=self.rows()
        self.assertEqual((agent,kind),('Plan','LLM_CALL'))            # the gateway's own agent, whatever the header says
        self.assertEqual({k:p[k] for k in ('provider','model','stream','status','ok','prompt_tokens','completion_tokens','total_tokens','cached_tokens','finish_reason')},
            dict(provider='deepseek',model='deepseek-flash',stream=False,status=200,ok=True,prompt_tokens=50,completion_tokens=10,total_tokens=60,cached_tokens=40,finish_reason='stop'))
        self.assertEqual(p['_ramf_run'],dict(pod='u01-plan',namespace='ns-u01',uid='p1',run='R-7'))
        self.assertTrue(0<p['first_byte_ms']<=p['latency_ms'] and p['request_bytes']>0 and p['response_bytes']>0)
        self.assertNotIn('launch code',json.dumps(self.rows())+''.join(self.logs));self.assertNotIn('sk-',json.dumps(self.rows()))
    def test_the_gateway_key_is_used_when_the_agent_sends_none(self):
        self.post('/deepseek/v1/chat/completions',{'model':'m','messages':[]})
        self.post('/qwen/v1/chat/completions',{'model':'m','messages':[]})
        self.assertEqual(self.up.seen[0][1]['Authorization'],'Bearer sk-from-gateway')
        self.assertNotIn('Authorization',self.up.seen[1][1])
    def test_a_stream_is_relayed_as_sent_and_tokens_are_captured_without_the_agent_asking(self):
        status,ctype,raw=self.post('/qwen/v1/chat/completions',{'model':'qwen-plus','stream':True,'messages':[{'role':'user','content':'hi'}]},raw=True)
        self.assertEqual((status,ctype),(200,'text/event-stream'))
        events=[l for l in raw.decode().split('\n\n') if l]
        self.assertEqual(len(events),5);self.assertEqual(events[-1],'data: [DONE]')       # 4 chunks + DONE: the usage chunk the gateway asked for is not passed on
        self.assertNotIn('usage',raw.decode())
        self.assertEqual(self.up.seen[0][2]['stream_options'],{'include_usage':True})
        p=self.rows()[0][2]
        self.assertEqual({k:p[k] for k in ('model','stream','ok','prompt_tokens','completion_tokens','total_tokens','cached_tokens','reasoning_tokens','finish_reason','tool_calls')},
            dict(model='qwen-plus-2026',stream=True,ok=True,prompt_tokens=120,completion_tokens=30,total_tokens=150,cached_tokens=100,reasoning_tokens=7,finish_reason='tool_calls',tool_calls=1))
        self.assertLess(p['first_byte_ms'],p['latency_ms'])
        # an agent that asks for usage itself gets the chunk, and the request is passed on untouched
        body={'model':'qwen-plus','stream':True,'stream_options':{'include_usage':True},'messages':[]}
        _,_,raw=self.post('/qwen/v1/chat/completions',body,raw=True)
        self.assertEqual(len([l for l in raw.decode().split('\n\n') if l]),6);self.assertIn('"usage"',raw.decode())
        self.assertEqual(self.up.seen[1][2],body)
    def test_provider_errors_reach_the_agent_and_are_recorded(self):
        self.up.mode='401'
        status,_,reply=self.post('/qwen/v1/chat/completions',{'model':'qwen-plus','messages':[]})
        self.assertEqual((status,reply['error']['message']),(401,'Incorrect API key'))
        p=self.rows()[0][2]
        self.assertEqual((p['status'],p['ok'],p['error'],p['model']),(401,False,'http_401','qwen-plus'))
        self.assertNotIn('total_tokens',p)
    def test_an_unreachable_provider_is_a_502_and_is_recorded(self):
        self.gw.providers['qwen']=llm_gateway.Upstream('qwen','http://127.0.0.1:9/v1','')
        status,_,reply=self.post('/qwen/v1/chat/completions',{'model':'m','messages':[]})
        self.assertEqual((status,reply['error']['type']),(502,'gateway_upstream_unreachable'))
        self.assertEqual((self.rows()[0][2]['status'],self.rows()[0][2]['error']),(502,'upstream_unreachable'))
    def test_a_database_failure_does_not_touch_the_model_call(self):
        self.db.execute('DROP TABLE am_outbox_event')
        status,_,reply=self.post('/deepseek/v1/chat/completions',{'model':'m','messages':[]})
        self.assertEqual((status,reply['usage']['total_tokens']),(200,60))
        self.settle()
        self.assertEqual((self.gw.stats['calls'],self.gw.stats['recorded'],self.gw.stats['not_recorded']),(1,0,1))
        self.assertIn('model call not recorded',self.logs[0])
    def test_other_requests_pass_through_unrecorded_and_bad_ones_are_refused(self):
        c=http.client.HTTPConnection('127.0.0.1',self.port,timeout=10)
        c.request('GET','/qwen/v1/models');r=c.getresponse();self.assertEqual((r.status,json.loads(r.read())['data'][0]['id']),(200,'m1'))
        c.request('GET','/healthz');r=c.getresponse();h=json.loads(r.read());self.assertEqual((h['calls'],h['providers']),(0,['deepseek','qwen']))
        c.close()
        self.assertEqual(self.post('/openai/v1/chat/completions',{})[0],404)
        self.assertEqual(self.post('/qwen/chat/completions',{})[0],404)
        status,_,_=self.post('/qwen/v1/chat/completions',b'{not json',raw=True)        # the provider answers malformed bodies; it is still a recorded call
        self.assertEqual(status,200)
        self.assertEqual(len(self.rows()),1)
        self.post('/qwen/v1/chat/completions',{'model':'m','messages':[]},{'x-ramf-run-id':'x'*200})
        self.assertEqual(self.rows()[-1][2]['_ramf_run']['run'],'')
    def test_one_kept_alive_connection_carries_streams_plain_calls_and_errors(self):
        c=http.client.HTTPConnection('127.0.0.1',self.port,timeout=20)
        def go(path,body):
            self.expected+=1
            c.request('POST',path,json.dumps(body).encode(),{'Content-Type':'application/json'})
            r=c.getresponse();return r.status,r.read()
        for _ in range(3):
            s1,raw=go('/qwen/v1/chat/completions',{'model':'qwen-plus','stream':True,'messages':[]})
            s2,plain=go('/deepseek/v1/chat/completions',{'model':'m','messages':[]})
            self.assertEqual((s1,raw.decode().count('data: '),s2,json.loads(plain)['usage']['total_tokens']),(200,5,200,60))
        self.up.mode='401'
        self.assertEqual(go('/qwen/v1/chat/completions',{'model':'m','messages':[]})[0],401)
        self.up.mode='ok'
        self.assertEqual(go('/deepseek/v1/chat/completions',{'model':'m','messages':[]})[0],200)
        c.close()
        self.assertEqual([r[2]['status'] for r in self.rows()],[200]*6+[401,200])
        self.assertLessEqual(len({h[1].get('Host') for h in self.up.seen}),1)

    def test_many_agents_at_once(self):
        self.up.delay=.05
        errors=[]
        def one(i):
            try:
                s,_,r=self.post('/deepseek/v1/chat/completions',{'model':'m','messages':[]},{'x-ramf-run-id':'R-%d'%i})
                if s!=200 or r['usage']['total_tokens']!=60:errors.append(s)
            except Exception as e:errors.append(e)
        ts=[threading.Thread(target=one,args=(i,)) for i in range(60)]
        t0=time.monotonic()
        for t in ts:t.start()
        for t in ts:t.join()
        self.assertEqual(errors,[]);self.assertGreaterEqual(self.up.peak,10)       # the provider saw them in parallel, not one after another
        rows=self.rows()
        self.assertEqual((len(rows),len({r[2]['_ramf_run']['run'] for r in rows}),sum(r[2]['total_tokens'] for r in rows)),(60,60,3600))

class SharedByOneUser(Case):
    agent=None
    def test_the_agent_is_named_per_request_within_this_users_agents(self):
        self.assertEqual(self.post('/qwen/v1/chat/completions',{'model':'m','messages':[]},{'x-ramf-agent':'Code'})[0],200)
        self.assertEqual(self.post('/qwen/v1/chat/completions',{'model':'m','messages':[]})[0],400)
        self.assertEqual(self.post('/qwen/v1/chat/completions',{'model':'m','messages':[]},{'x-ramf-agent':'Review'})[0],400)
        self.assertEqual([r[0] for r in self.rows()],['Code']);self.assertEqual(len(self.up.seen),1)

class Usage(Case):
    def test_usage_tool_and_run_views(self):
        roster={'U01':['Plan','Code'],'U02':['Plan']}
        self.post('/deepseek/v1/chat/completions',{'model':'deepseek-flash','messages':[]},{'x-ramf-run-id':'R-1'})
        self.post('/qwen/v1/chat/completions',{'model':'qwen-plus','stream':True,'messages':[]},raw=True)
        self.up.mode='500'
        self.post('/qwen/v1/chat/completions',{'model':'qwen-plus','messages':[]})
        self.settle()
        admin=insight.Scope(self.db,'lab',None,roster)
        u=json.loads(insight.call(admin,'model_usage',{}))
        t=u['totals']
        self.assertEqual((t['calls'],t['failed'],t['prompt_tokens'],t['completion_tokens'],t['total_tokens'],t['cached_tokens'],t['reasoning_tokens'],t['calls_without_token_counts']),(3,1,170,40,210,140,7,0))
        self.assertEqual([(m['provider'],m['model'],m['calls'],m['failed'],m['total_tokens']) for m in u['by_model']],[('qwen','qwen-plus-2026',1,0,150),('deepseek','deepseek-flash',1,0,60),('qwen','qwen-plus',1,1,0)])
        self.assertEqual([(a['user'],a['agent'],a['calls']) for a in u['by_agent']],[('U01','Plan',3)])
        self.assertTrue(t['latency']['max_ms']>0 and u['slowest'][0]['pod']=='u01-plan' and not u['incomplete'])
        self.assertEqual(json.loads(insight.call(insight.Scope(self.db,'lab','U02',roster),'model_usage',{}))['totals']['calls'],0)
        with self.assertRaises(insight.ToolError):insight.call(insight.Scope(self.db,'lab','U02',roster),'model_usage',{'user':'U01'})
        with self.assertRaises(insight.ToolError):insight.call(admin,'model_usage',{'minutes':0})
        # model calls stay out of the run views
        self.assertEqual(read(self.db,'lab',None,roster,time.time_ns())['events'],[])
        self.assertEqual(json.loads(insight.call(admin,'fleet_overview',{}))['events'],0)

if __name__=='__main__':unittest.main()

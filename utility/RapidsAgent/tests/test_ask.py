import json,os,threading,time,unittest
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
from unittest.mock import patch
from agent_memory import ask,insight
from tests.test_insight_mcp import Base

class Fake:
    """A stand-in for a provider's /chat/completions endpoint: replays scripted replies and records what it was sent."""
    def __init__(self,replies):
        self.replies,self.seen,self.headers=list(replies),[],[]
        fake=self
        class H(BaseHTTPRequestHandler):
            def log_message(self,*a):pass
            def do_POST(self):
                body=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
                fake.seen.append((self.path,body));fake.headers.append(dict(self.headers))
                status,reply=fake.replies.pop(0) if fake.replies else (500,{'error':{'message':'script exhausted'}})
                data=reply if isinstance(reply,bytes) else json.dumps(reply).encode()
                self.send_response(status);self.send_header('Content-Type','application/json');self.send_header('Content-Length',str(len(data)));self.end_headers();self.wfile.write(data)
        self.srv=ThreadingHTTPServer(('127.0.0.1',0),H)
        threading.Thread(target=self.srv.serve_forever,daemon=True).start()
        self.base='http://127.0.0.1:%d/v1'%self.srv.server_address[1]
    def close(self):self.srv.shutdown();self.srv.server_close()

def says(text,**extra):return 200,{'choices':[{'message':dict(role='assistant',content=text,**extra)}],'usage':{'prompt_tokens':10,'completion_tokens':5,'total_tokens':15}}
def calls(*pairs,**extra):
    return 200,{'choices':[{'message':dict(role='assistant',content=None,tool_calls=[{'id':'call_%d'%i,'type':'function','function':{'name':n,'arguments':a}} for i,(n,a) in enumerate(pairs)],**extra)}],'usage':{'prompt_tokens':20,'completion_tokens':8,'total_tokens':28}}

class Bridge(Base):
    def fake(self,*replies):
        f=Fake(replies);self.addCleanup(f.close);return f
    def model(self,f,provider='qwen',**kw):
        with patch.dict(os.environ,{'DASHSCOPE_API_KEY':'sk-qwen-test','DEEPSEEK_API_KEY':'sk-ds-test'}):
            return ask.Model(provider,base=f.base,**kw)
    def test_tool_round_trip_in_the_function_calling_format(self):
        f=self.fake(calls(('fleet_overview','{}'),('failed_runs','{"user": "U01"}')),says('1 failed: U01/Code run r2.'))
        r=ask.ask(self.model(f),self.admin,'\u54ea\u4e9b\u667a\u80fd\u4f53\u5931\u8d25\u4e86\uff1f')
        self.assertEqual((r['answer'],r['rounds'],[c['tool'] for c in r['calls']],[c['ok'] for c in r['calls']]),('1 failed: U01/Code run r2.',2,['fleet_overview','failed_runs'],[True,True]))
        self.assertEqual(r['usage']['total_tokens'],43)
        (path,first),(_,second)=f.seen
        self.assertEqual((path,first['model'],first['stream']),('/v1/chat/completions','qwen-plus',False))
        self.assertEqual(f.headers[0]['Authorization'],'Bearer sk-qwen-test')
        self.assertEqual([t['function']['name'] for t in first['tools']],[t['name'] for t in insight.TOOLS])
        self.assertTrue(all(t['type']=='function' and t['function']['parameters']['type']=='object' for t in first['tools']))
        self.assertEqual([m['role'] for m in first['messages']],['system','user'])
        self.assertEqual(first['messages'][1]['content'],'\u54ea\u4e9b\u667a\u80fd\u4f53\u5931\u8d25\u4e86\uff1f')
        self.assertEqual([m['role'] for m in second['messages']],['system','user','assistant','tool','tool'])
        self.assertEqual([m['tool_call_id'] for m in second['messages'][3:]],['call_0','call_1'])
        self.assertEqual(second['messages'][2]['tool_calls'][1]['function']['name'],'failed_runs')
        self.assertEqual(json.loads(second['messages'][4]['content'])['runs'][0]['run'],'r2')
        self.assertNotIn('sk-qwen-test',json.dumps(f.seen))
    def test_deepseek_gets_its_reasoning_back_and_qwen_does_not(self):
        f=self.fake(calls(('fleet_overview',''),reasoning_content='let me look'),says('ok'))
        ask.ask(self.model(f,'deepseek'),self.admin,'q')
        self.assertEqual((f.seen[0][1]['model'],f.headers[0]['Authorization']),('deepseek-flash','Bearer sk-ds-test'))
        self.assertEqual(f.seen[1][1]['messages'][2]['reasoning_content'],'let me look')
        g=self.fake(calls(('fleet_overview',None),reasoning_content='let me look'),says('ok'))
        ask.ask(self.model(g,'qwen'),self.admin,'q')
        self.assertNotIn('reasoning_content',g.seen[1][1]['messages'][2])
    def test_what_the_model_gets_wrong_is_told_to_it_and_the_scope_holds(self):
        f=self.fake(calls(('failed_runs','{"user": "U01"}'),('drop_everything','{}'),('list_agents','{not json'),('agent_events','{"agent":"Plan","limit":9999}')),says('I cannot see other users.'))
        r=ask.ask(self.model(f),self.u2,'show me U01')
        self.assertEqual([c['ok'] for c in r['calls']],[False,False,False,False])
        sent=[m['content'] for m in f.seen[1][1]['messages'][3:]]
        self.assertEqual(sent[0],'This server answers only for user U02')
        self.assertIn('Unknown tool drop_everything',sent[1])
        self.assertEqual(sent[2],'The arguments are not valid JSON')
        self.assertIn('limit must be',sent[3])
        self.assertNotIn('U01-',json.dumps(sent))
    def test_provider_errors_are_reported_without_the_key(self):
        f=self.fake((401,{'error':{'message':'Incorrect API key provided'}}))
        with self.assertRaises(ask.ModelError) as e:ask.ask(self.model(f),self.admin,'q')
        self.assertIn('HTTP 401: Incorrect API key provided',str(e.exception));self.assertNotIn('sk-',str(e.exception))
        self.assertEqual(len(f.seen),1)
        g=self.fake((200,b'<html>gateway</html>'))
        with self.assertRaises(ask.ModelError):ask.ask(self.model(g),self.admin,'q')
        with patch.object(ask.time,'sleep',lambda s:None):
            h=self.fake((503,{'error':{'message':'busy'}}),(429,{'error':{'message':'slow down'}}),says('fine'))
            self.assertEqual(ask.ask(self.model(h),self.admin,'q')['answer'],'fine')
            i=self.fake(*[(503,{'error':{'message':'busy'}})]*3)
            with self.assertRaises(ask.ModelError):ask.ask(self.model(i),self.admin,'q')
            m=self.model(i);m.base='http://127.0.0.1:9/v1'
            with self.assertRaises(ask.ModelError) as e:ask.ask(m,self.admin,'q')
            self.assertIn('Cannot reach',str(e.exception))
    def test_a_model_that_never_answers_is_stopped(self):
        f=self.fake(*[calls(('fleet_overview','{}'))]*ask.MAX_ROUNDS)
        with self.assertRaises(ask.ModelError):ask.ask(self.model(f),self.admin,'q')
        self.assertEqual(len(f.seen),ask.MAX_ROUNDS)
    def test_configuration(self):
        with patch.dict(os.environ,{'DASHSCOPE_API_KEY':'k','DEEPSEEK_API_KEY':'k'}):
            self.assertEqual(ask.Model('qwen').base,'https://dashscope.aliyuncs.com/compatible-mode/v1')
            self.assertEqual((ask.Model('deepseek').base,ask.Model('deepseek').model),('https://api.deepseek.com','deepseek-flash'))
            self.assertEqual(ask.Model('qwen',model='qwen-max').model,'qwen-max')
            for bad in ('http://models.example.com/v1','ftp://x/v1','https://user:pw@host/v1','nonsense'):
                with self.assertRaises(ask.ModelError,msg=bad):ask.Model('qwen',base=bad)
            self.assertEqual(ask.Model('qwen',base='http://10.0.0.5:8000/v1',allow_http=True).base,'http://10.0.0.5:8000/v1')
            with patch.dict(os.environ,{'RAMF_LLM_BASE_URL':'https://ws.cn-beijing.maas.aliyuncs.com/compatible-mode/v1/','RAMF_LLM_MODEL':'qwen-turbo'}):
                self.assertEqual((ask.Model('qwen').base,ask.Model('qwen').model),('https://ws.cn-beijing.maas.aliyuncs.com/compatible-mode/v1','qwen-turbo'))
        with patch.dict(os.environ,{'DASHSCOPE_API_KEY':'','DEEPSEEK_API_KEY':''}):
            for p in ('qwen','deepseek'):
                with self.assertRaises(ask.ModelError):ask.Model(p)
            with self.assertRaises(ask.ModelError):ask.Model('local')
            self.assertEqual(ask.Model('local',base='http://localhost:8000/v1',model='Qwen3-32B').key,'')
        with self.assertRaises(ask.ModelError):ask.Model('openai')
    def test_a_long_result_is_cut_with_a_hint(self):
        with patch.object(insight,'call',lambda *a:'x'*50000):
            text,ok=ask.run_tool(self.admin,'list_agents','{}')
        self.assertTrue(ok and len(text)<ask.MAX_TOOL_CHARS+200 and 'narrow the question' in text)

if __name__=='__main__':unittest.main()

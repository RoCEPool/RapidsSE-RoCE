import io,json,os,subprocess,sys,tempfile,time,unittest
from pathlib import Path
from agent_memory import insight,mcp
from agent_memory.fleet import ROOT,SqliteConnection

M={"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}}
ROSTER={"U01":["Plan","Code"],"U02":["Plan","Code"],"U03":["Plan"]}

def fill(db,now):
    """U01/Plan succeeded, U01/Code failed, U02/Plan still running, U02/Code idle, U03/Plan succeeded 20 minutes ago."""
    db.execute((ROOT/'sql/003_se_observer.sql').read_text())
    n=[0]
    def ev(user,agent,run,kind,ago,**payload):
        n[0]+=1
        payload['_ramf_run']=dict(run=run,pod=user.lower()+'-'+agent.lower(),namespace='ns-'+user.lower(),uid='x')
        db.execute('INSERT INTO am_outbox_event VALUES (?,?,?,?,?,?,?,?,?,?,?,?)',
            (str(n[0]),'lab',user,agent,'dev','RUN',run,kind,json.dumps(payload),'PENDING',now-int(ago*1e9),None))
    t=now-40*10**9
    ev('U01','Plan','r1','RUN_STARTED',50)
    ev('U01','Plan','r1','GPU_CONSUMED',40,byte_count=2097152,ssd_read_at_ns=t,dram_ready_at_ns=t+4000000,hbm_commit_at_ns=t+6000000,consumed_at_ns=t+7000000,deadline_met=True)
    ev('U01','Plan','r1','RUN_SUCCEEDED',30)
    ev('U01','Code','r2','RUN_STARTED',25)
    ev('U01','Code','r2','GPU_CONSUMED',22,byte_count=1048576,ssd_read_at_ns=t,dram_ready_at_ns=t+10000000,hbm_commit_at_ns=t+30000000,consumed_at_ns=t+60000000,deadline_met=False)
    ev('U01','Code','r2','RUN_FAILED',20)
    ev('U02','Plan','r3','RUN_STARTED',10)
    ev('U03','Plan','r0','RUN_STARTED',1210)
    ev('U03','Plan','r0','RUN_SUCCEEDED',1200)
    ev('U09','Ghost','r9','RUN_STARTED',5)            # not in the roster
    db.execute('INSERT INTO am_outbox_event VALUES (?,?,?,?,?,?,?,?,?,?,?,?)',('t2','other','U01','Plan','dev','RUN','rx','RUN_FAILED','{}','PENDING',now-10**9,None))

class Base(unittest.TestCase):
    def setUp(self):
        tmp=tempfile.TemporaryDirectory();self.addCleanup(tmp.cleanup)
        self.db=SqliteConnection(Path(tmp.name)/'t');self.addCleanup(self.db.close)
        self.now=time.time_ns()
        fill(self.db,self.now)
        self.admin=insight.Scope(self.db,'lab',None,ROSTER,clock=lambda:self.now)
        self.u1=insight.Scope(self.db,'lab','U01',ROSTER,clock=lambda:self.now)
        self.u2=insight.Scope(self.db,'lab','U02',ROSTER,clock=lambda:self.now)
    def call(self,scope,name,**args):
        return json.loads(insight.call(scope,name,args))

class Tools(Base):
    def test_overview_counts_only_this_tenant_and_window(self):
        o=self.call(self.admin,'fleet_overview')
        self.assertEqual((o['users'],o['agents'],o['agents_with_activity']),(3,5,3))
        self.assertEqual(o['runs'],dict(running=1,succeeded=1,failed=1))
        self.assertEqual((o['events'],o['deadline_missed'],o['incomplete'],o['agents_outside_roster']),(7,1,False,1))
    def test_agents_and_states(self):
        a={(r['user'],r['agent']):r for r in self.call(self.admin,'list_agents')['agents']}
        self.assertEqual({k:v['state'] for k,v in a.items()},{('U01','Plan'):'succeeded',('U01','Code'):'failed',('U02','Plan'):'running',('U02','Code'):'idle',('U03','Plan'):'idle'})
        self.assertEqual((a['U01','Code']['run'],a['U01','Code']['pod'],a['U01','Code']['namespace'],a['U01','Code']['seconds_ago']),('r2','u01-code','ns-u01',20.0))
        self.assertEqual([r['agent'] for r in self.call(self.admin,'list_agents',state='idle')['agents']],['Code','Plan'])
    def test_failed_runs_and_latency(self):
        f=self.call(self.admin,'failed_runs')
        self.assertEqual((f['total'],f['runs'][0]['user'],f['runs'][0]['agent'],f['runs'][0]['run'],f['runs'][0]['events_before_failure']),(1,'U01','Code','r2',2))
        d=self.call(self.admin,'delivery_latency')
        self.assertEqual((d['deliveries'],d['deadline_missed']),(2,1))
        self.assertEqual(d['stages']['end_to_end']['max_ms'],60.0)
        self.assertEqual((d['slowest'][0]['agent'],d['slowest'][0]['megabytes']),('Code',1.0))
        self.assertEqual(self.call(self.u2,'delivery_latency')['stages']['end_to_end'],None)
    def test_agent_events_reach_past_the_window(self):
        e=self.call(self.admin,'agent_events',user='U03',agent='Plan')['events']
        self.assertEqual([(x['event'],x['seconds_ago']) for x in e],[('RUN_SUCCEEDED',1200.0),('RUN_STARTED',1210.0)])
        self.assertEqual(len(self.call(self.u1,'agent_events',agent='Plan',limit=2)['events']),2)
    def test_a_user_scope_cannot_be_widened(self):
        self.assertEqual(self.call(self.u1,'fleet_overview')['runs'],dict(running=0,succeeded=1,failed=1))
        self.assertEqual(self.call(self.u2,'failed_runs')['total'],0)
        self.assertEqual({r['user'] for r in self.call(self.u2,'list_agents')['agents']},{'U02'})
        for name,args in [('fleet_overview',dict(user='U01')),('failed_runs',dict(user='U01')),('list_agents',dict(user='U01')),('delivery_latency',dict(user='U03')),('agent_events',dict(user='U01',agent='Code'))]:
            with self.assertRaises(insight.ToolError):insight.call(self.u2,name,args)
        self.assertNotIn('U01',insight.call(self.u2,'list_agents',{})+insight.call(self.u2,'fleet_overview',{}))
        with self.assertRaises(ValueError):insight.Scope(self.db,'lab','U77',ROSTER)
    def test_bad_arguments_are_refused_with_a_reason(self):
        for name,args in [('agent_events',dict(user='U01')),('agent_events',dict(agent='Plan')),('agent_events',dict(user='U01',agent='Nope')),
                          ('agent_events',dict(user='U01',agent='Plan',limit=0)),('agent_events',dict(user='U01',agent='Plan',limit='5')),
                          ('list_agents',dict(state='broken')),('fleet_overview',dict(user="x' OR 1=1 --")),('fleet_overview',dict(tenant='other')),('failed_runs',dict(user=7))]:
            with self.assertRaises(insight.ToolError,msg=(name,args)):insight.call(self.admin,name,args)
        with self.assertRaises(insight.ToolError):insight.call(self.admin,'fleet_overview',[1])

class Protocol(Base):
    def setUp(self):
        super().setUp()
        self.s=mcp.Server(self.u1)
    def rpc(self,method,params=None,rid=1,modern=True):
        p=dict(params or {})
        if modern:p['_meta']=M
        return self.s.handle(dict(jsonrpc='2.0',id=rid,method=method,params=p))
    def test_modern_requests_need_no_handshake(self):
        d=self.rpc('server/discover')['result']
        self.assertEqual((d['supportedVersions'],d['capabilities'],d['resultType']),(['2026-07-28'],{'tools':{}},'complete'))
        self.assertEqual(d['_meta']['io.modelcontextprotocol/serverInfo']['name'],'rapidsagent-observer')
        t=self.rpc('tools/list')['result']
        self.assertEqual([x['name'] for x in t['tools']],['fleet_overview','list_agents','failed_runs','agent_events','delivery_latency','model_usage'])
        self.assertTrue(all(x['inputSchema']['type']=='object' and x['description'] for x in t['tools']))
        r=self.rpc('tools/call',dict(name='failed_runs',arguments={}))['result']
        self.assertEqual((r['isError'],r['resultType'],json.loads(r['content'][0]['text'])['total']),(False,'complete',1))
    def test_version_and_metadata_errors(self):
        e=self.s.handle(dict(jsonrpc='2.0',id=1,method='tools/list',params={'_meta':{'io.modelcontextprotocol/protocolVersion':'1900-01-01','io.modelcontextprotocol/clientCapabilities':{}}}))['error']
        self.assertEqual((e['code'],e['data']['requested'],e['data']['supported'][0]),(-32022,'1900-01-01','2026-07-28'))
        self.assertEqual(self.rpc('tools/list',modern=False)['error']['code'],-32602)       # no era chosen
        self.assertEqual(self.rpc('server/discover',modern=False)['error']['code'],-32602)
        self.assertEqual(self.s.handle(dict(jsonrpc='2.0',id=1,method='tools/list',params={'_meta':{'io.modelcontextprotocol/protocolVersion':'2026-07-28'}}))['error']['code'],-32602)
    def test_legacy_handshake(self):
        i=self.rpc('initialize',dict(protocolVersion='2025-06-18',capabilities={},clientInfo=dict(name='c',version='1')),modern=False)['result']
        self.assertEqual((i['protocolVersion'],i['capabilities'],i['serverInfo']['name']),('2025-06-18',{'tools':{}},'rapidsagent-observer'))
        self.assertIsNone(self.s.handle(dict(jsonrpc='2.0',method='notifications/initialized')))
        self.assertEqual(self.rpc('ping',modern=False)['result'],{})
        r=self.rpc('tools/call',dict(name='fleet_overview'),modern=False)['result']
        self.assertNotIn('resultType',r)
        self.assertEqual(json.loads(r['content'][0]['text'])['agents'],2)
        self.assertEqual(mcp.Server(self.u1).handle(dict(jsonrpc='2.0',id=1,method='initialize',params=dict(protocolVersion='2030-01-01')))['result']['protocolVersion'],'2025-11-25')
    def test_tool_failures_are_results_and_protocol_failures_are_errors(self):
        r=self.rpc('tools/call',dict(name='failed_runs',arguments=dict(user='U02')))['result']
        self.assertEqual((r['isError'],r['content'][0]['text']),(True,'This server answers only for user U01'))
        self.assertEqual(self.rpc('tools/call',dict(name='drop_table'))['error']['code'],-32602)
        self.assertEqual(self.rpc('resources/list')['error']['code'],-32601)
        self.assertEqual(self.s.handle(dict(jsonrpc='2.0',id=1,method='tools/list',params=[1]))['error']['code'],-32602)
        self.assertEqual(self.s.handle([1])['error']['code'],-32600)
        self.assertEqual(self.s.handle(dict(jsonrpc='2.0',id=None,method='ping',params={'_meta':M}))['error']['code'],-32600)
        self.db.close()
        r=mcp.Server(insight.Scope(self.db,'lab','U01',ROSTER)).handle(dict(jsonrpc='2.0',id=1,method='tools/call',params=dict(name='fleet_overview',_meta=M)))['result']
        self.assertTrue(r['isError'] and 'could not read' in r['content'][0]['text'])
    def test_stream_one_message_per_line(self):
        out=io.StringIO()
        lines=['\n','{broken\n',json.dumps(dict(jsonrpc='2.0',method='notifications/cancelled',params={}))+'\n',
               json.dumps(dict(jsonrpc='2.0',id='a',method='tools/call',params=dict(name='agent_events',arguments=dict(agent='Plan'),_meta=M)))+'\n']
        mcp.serve(self.s,lines,out)
        got=out.getvalue().splitlines()
        self.assertEqual(len(got),2)
        self.assertEqual(json.loads(got[0])['error']['code'],-32700)
        self.assertEqual(json.loads(got[1])['id'],'a')

class Process(unittest.TestCase):
    def test_demo_server_as_a_subprocess_writes_only_protocol_to_stdout(self):
        env=dict(os.environ,RAMF_USER_ID='U07');env.pop('RAMF_ROSTER',None)
        msgs=[dict(jsonrpc='2.0',id=1,method='server/discover',params={'_meta':M}),
              dict(jsonrpc='2.0',id=2,method='tools/call',params=dict(name='list_agents',arguments={},_meta=M)),
              dict(jsonrpc='2.0',id=3,method='tools/call',params=dict(name='fleet_overview',arguments=dict(user='U08'),_meta=M))]
        p=subprocess.run([sys.executable,'-m','agent_memory.mcp','demo'],input=''.join(json.dumps(m)+'\n' for m in msgs),capture_output=True,text=True,cwd=ROOT,env=env,timeout=120)
        self.assertEqual(p.returncode,0,p.stderr)
        out=[json.loads(l) for l in p.stdout.splitlines()]
        self.assertEqual([o['id'] for o in out],[1,2,3])
        agents=json.loads(out[1]['result']['content'][0]['text'])
        self.assertEqual((agents['total'],{a['user'] for a in agents['agents']}),(5,{'U07'}))
        self.assertTrue(out[2]['result']['isError'])
        self.assertIn('ready (user U07)',p.stderr)

if __name__=='__main__':unittest.main()

import unittest,tempfile,json,time
from pathlib import Path
from agent_memory.fleet import ROOT,read,SqliteConnection

class Fleet(unittest.TestCase):
    def setUp(self):
        tmp=tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.db=SqliteConnection(Path(tmp.name)/'test')
        self.addCleanup(self.db.close)
        self.db.execute((ROOT/'sql/003_se_observer.sql').read_text())
        self.roster=json.loads((ROOT/'fleet.json').read_text())
        self.now=time.time_ns()
        for i,(u,agents) in enumerate(self.roster.items()):
            for j,a in enumerate(agents):
                for k in range(5):
                    self.db.execute('INSERT INTO am_outbox_event VALUES (?,?,?,?,?,?,?,?,?,?,?,?)',
                      (str(i*25+j*5+k),'tenant',u,a,'dev','RUN','r','RUN_STARTED',json.dumps({'private':'secret','_ramf_run':{'run':str(k),'pod':u}}),'PENDING',self.now-(25*i+5*j+k)*100000000,None))
    def test_admin(self):
        d=read(self.db,'tenant',None,self.roster,self.now)
        self.assertFalse(d['partial'])
        self.assertEqual(len(d['events']),1250)
        self.assertEqual(len({(r[1],r[2]) for r in d['events']}),250)
        self.assertNotIn('secret',str(d))
    def test_50_scopes(self):
        for u in self.roster:
            d=read(self.db,'tenant',u,self.roster,self.now)
            self.assertEqual(set(d['roster']),{u})
            self.assertEqual({r[1] for r in d['events']},{u})
            self.assertEqual(len(set(r[2] for r in d['events'])),5)
            self.assertEqual(len(d['events']),25)
            self.assertNotIn('secret',str(d))
        self.assertEqual(read(self.db,'other',None,self.roster,self.now)['events'],[])
        with self.assertRaises(ValueError):read(self.db,'tenant','unknown',self.roster,self.now)
    def test_empty(self):
        d=read(self.db,'tenant',None,self.roster,self.now+301000000000)
        self.assertFalse(d['events'])
        self.assertEqual(len(d['roster']),50)

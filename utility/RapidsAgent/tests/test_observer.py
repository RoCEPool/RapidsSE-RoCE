import os
import tempfile
import unittest
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
from unittest.mock import patch
from agent_memory import AgentMemoryService,IdentityScope
from agent_memory.observer import recent
from agent_memory.run_tags import observe_run,current
from tests.helpers import make_config,unit_vector

class RunTests(unittest.TestCase):
    def setUp(self):
        tmp=tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        env=patch.dict(os.environ,{k:"" for k in ("RAMF_TENANT_ID","RAMF_USER_ID","RAMF_AGENT_ID","RAMF_MEMORY_ID")})
        env.start()
        self.addCleanup(env.stop)
        self.s=AgentMemoryService(str(make_config(Path(tmp.name))))
        self.addCleanup(self.s.close)
        self.a=IdentityScope("t","u","agent","s")
        self.s.create_instance(self.a)
        self.db=self.s.metadata.sql

    def test_parallel_runs(self):
        def call(i):
            with observe_run(self.s,self.a,pod="p"+str(i),uid=str(i),namespace="dev") as rid:
                self.s.put_memory(self.a,"do-not-show",unit_vector(i))
            return rid
        with ThreadPoolExecutor(4) as pool:
            ids=list(pool.map(call,range(4)))
        self.assertEqual(len(set(ids)),4)
        rows=recent(self.db,"t","u","agent")
        self.assertNotIn("do-not-show",str(rows))
        for i,rid in enumerate(ids):
            part=[r for r in rows if r["run"]==rid]
            self.assertEqual({r["uid"] for r in part},{str(i)})
            self.assertEqual([r["event"] for r in part],["RUN_SUCCEEDED","MEMORY_COMMITTED","MEMORY_PREPARING","RUN_STARTED"])

    def test_failure(self):
        with self.assertRaisesRegex(RuntimeError,"sensitive"):
            with observe_run(self.s,self.a):
                raise RuntimeError("sensitive")
        self.assertIsNone(current.get())
        self.assertEqual(recent(self.db,"t","u")[0]["event"],"RUN_FAILED")
        self.assertNotIn("sensitive",str(recent(self.db,"t","u")))

    def test_filter(self):
        with observe_run(self.s,self.a):
            pass
        for args in [("t","v"),("z","u"),("t","u","nobody")]:
            self.assertEqual(recent(self.db,*args),[])
        # a quote or backslash never reaches the database: RapidsSE cannot take them in a literal
        for args in [("t","u","' OR 1=1 --"),("t","u","a\\b"),("t'","u")]:
            with self.assertRaises(ValueError):
                recent(self.db,*args)

    def test_identity(self):
        with patch.dict(os.environ,{"RAMF_AGENT_ID":"other"}),self.assertRaises(ValueError):
            with observe_run(self.s,self.a):
                pass

    def test_old_events(self):
        self.s.put_memory(self.a,"legacy",unit_vector(1))
        rows=recent(self.db,"t","u")
        self.assertTrue(rows)
        self.assertNotIn("run",rows[0])

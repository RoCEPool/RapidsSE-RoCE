import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
from agent_memory.metadata import SqliteConnection
from agent_memory.observer import recent
from agent_memory.se_events import observed_task

class WriterTest(unittest.TestCase):
    def setUp(self):
        tmp=tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.db=SqliteConnection(Path(tmp.name)/"test.db")
        self.addCleanup(self.db.close)
        self.db.execute((Path(__file__).resolve().parents[1]/"sql/003_se_observer.sql").read_text())
        env=patch.dict(os.environ,RAMF_TENANT_ID="a",RAMF_USER_ID="b",RAMF_AGENT_ID="c",
                       RAMF_MEMORY_ID="m",POD_NAME="p",POD_UID="id",POD_NAMESPACE="ns")
        env.start()
        self.addCleanup(env.stop)

    def test_writer(self):
        with observed_task(self.db) as rid:
            self.assertEqual(recent(self.db,"a","b")[0]["event"],"RUN_STARTED")
        rows=recent(self.db,"a","b")
        self.assertEqual([(r["run"],r["event"],r["uid"]) for r in rows],
                         [(rid,"RUN_SUCCEEDED","id"),(rid,"RUN_STARTED","id")])
        self.assertFalse(recent(self.db,"a","x"))

    def test_failed(self):
        with self.assertRaises(LookupError):
            with observed_task(self.db,"job"):
                raise LookupError("private")
        self.assertEqual(recent(self.db,"a","b")[0]["event"],"RUN_FAILED")

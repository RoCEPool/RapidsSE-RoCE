import os
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest.mock import patch

from agent_memory.errors import IsolationViolation
from agent_memory.metadata import SqliteConnection
from agent_memory.observer import recent, spool_options, jdbc
from agent_memory.run_tags import observe_run
from agent_memory.se_events import EventWriter, EventWriteError
from agent_memory.service import IdentityScope
from agent_memory import fleet

ROOT = Path(__file__).resolve().parents[1]


class Recording:
    """A database session that counts statements and can be made to fail."""

    def __init__(self, db):
        self.db, self.statements, self.fail = db, [], 0
        self.lock = threading.Lock()

    def execute(self, sql, params=()):
        with self.lock:
            if self.fail:
                self.fail -= 1
                raise RuntimeError("database unavailable")
            self.statements.append(len(params) // 11)
            return self.db.execute(sql, params)


class BatchedWriter(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.sqlite = SqliteConnection(Path(tmp.name) / "test.db")
        self.addCleanup(self.sqlite.close)
        self.sqlite.execute((ROOT / "sql/003_se_observer.sql").read_text())
        self.db = Recording(self.sqlite)
        env = patch.dict(os.environ, {k: "" for k in ("RAMF_TENANT_ID", "RAMF_USER_ID", "RAMF_AGENT_ID", "RAMF_MEMORY_ID")})
        env.start()
        self.addCleanup(env.stop)

    def run_agents(self, writer, users=50, agents=5):
        def one(u, a):
            with observe_run(writer, IdentityScope("lab", f"U{u:02}", f"A{a}", "dev"), run_id=f"R-{u}-{a}"):
                pass
        threads = [threading.Thread(target=one, args=(u, a)) for u in range(users) for a in range(agents)]
        for t in threads: t.start()
        for t in threads: t.join()

    def test_250_agents_are_written_in_few_statements(self):
        writer = EventWriter(self.db, batch_ms=50)
        self.addCleanup(writer.close)
        self.run_agents(writer)
        writer.flush()
        rows = self.sqlite.query("SELECT user_id,agent_id,event_type,aggregate_id FROM am_outbox_event")
        self.assertEqual(len(rows), 500)
        self.assertEqual(len({(u, a) for u, a, _, _ in rows}), 250)
        self.assertEqual(sorted(k for _, _, k, _ in rows).count("RUN_STARTED"), 250)
        self.assertLessEqual(len(self.db.statements), 20)          # not one statement per event
        self.assertEqual(sum(self.db.statements), 500)
        self.assertEqual(writer.stats["events"], 500)
        self.assertEqual(writer.stats["lost"], 0)

    def test_scopes_stay_separate_in_one_batch(self):
        writer = EventWriter(self.db, batch_ms=50)
        self.addCleanup(writer.close)
        self.run_agents(writer, users=3, agents=2)
        writer.flush()
        self.assertEqual({e["agent"] for e in recent(self.sqlite, "lab", "U01")}, {"A0", "A1"})
        self.assertEqual(len(recent(self.sqlite, "lab", "U01")), 4)
        self.assertEqual(recent(self.sqlite, "lab", "U09"), [])
        self.assertEqual(recent(self.sqlite, "other", "U01"), [])

    def test_a_failing_database_is_retried_then_reported(self):
        writer = EventWriter(self.db, batch_ms=20)
        self.db.fail = 1                                           # one failure: the batch is retried
        self.run_agents(writer, users=1, agents=2)
        writer.flush()
        self.assertEqual(len(self.sqlite.query("SELECT event_id FROM am_outbox_event")), 4)
        self.db.fail = 99                                          # never recovers: the loss is reported
        self.run_agents(writer, users=1, agents=1)
        with self.assertRaisesRegex(EventWriteError, "2 lifecycle events were not written"):
            writer.flush()
        self.assertEqual(writer.stats["lost"], 2)
        self.db.fail = 0
        writer.close()

    def test_the_task_does_not_wait_for_the_database(self):
        slow = Recording(self.sqlite)
        original = slow.execute
        slow.execute = lambda sql, params=(): (time.sleep(0.3), original(sql, params))[1]
        writer = EventWriter(slow, batch_ms=20)
        self.addCleanup(writer.close)
        started = time.monotonic()
        with observe_run(writer, IdentityScope("lab", "U01", "A0", "dev")):
            pass
        self.assertLess(time.monotonic() - started, 0.2)
        writer.flush()
        self.assertEqual(len(self.sqlite.query("SELECT event_id FROM am_outbox_event")), 2)

    def test_immediate_mode_is_unchanged(self):
        writer = EventWriter(self.db)
        with observe_run(writer, IdentityScope("lab", "U01", "A0", "dev")):
            self.assertEqual(recent(self.sqlite, "lab", "U01")[0]["event"], "RUN_STARTED")
        self.assertEqual(self.db.statements, [1, 1])


class SeLimits(unittest.TestCase):
    def test_identifiers_with_quote_or_backslash_are_refused(self):
        for bad in ("it's", "a\\b"):
            for position in range(4):
                parts = ["t", "u", "a", "m"]
                parts[position] = bad
                with self.assertRaises(IsolationViolation):
                    IdentityScope(*parts)
        IdentityScope("\u79df\u6237-1", "user.name@corp", "Plan", "dev")      # ordinary identifiers still pass

    def test_spool_options(self):
        with tempfile.TemporaryDirectory() as tmp:
            with patch.dict(os.environ, {"RAPIDS_SE_SPOOL_DIR": "", "RAPIDS_SE_SPOOL_SERVER_DIR": ""}):
                self.assertEqual(spool_options(), "")
            with patch.dict(os.environ, {"RAPIDS_SE_SPOOL_DIR": tmp, "RAPIDS_SE_SPOOL_SERVER_DIR": "/mnt/spool"}):
                self.assertEqual(spool_options(), f"?insertspooldir='{tmp}'&insertspoolserverdir='/mnt/spool'")
            with patch.dict(os.environ, {"RAPIDS_SE_SPOOL_DIR": tmp + "/missing"}), self.assertRaises(ValueError):
                spool_options()
            with patch.dict(os.environ, {"RAPIDS_SE_SPOOL_DIR": tmp, "RAPIDS_SE_SPOOL_SERVER_DIR": "/a'b"}), self.assertRaises(ValueError):
                spool_options()

    def test_driver_options_do_not_come_from_the_url(self):
        with patch.dict(os.environ, {"RAPIDS_JDBC_URL": "jdbc:se://h:9123?insertspooldir=/x", "RAPIDS_JDBC_USER": "u", "RAPIDS_JDBC_PASSWORD": "p"}):
            with self.assertRaises(ValueError):
                jdbc()

    def test_bundled_driver_is_the_one_the_observer_loads(self):
        from agent_memory.observer import SE_DRIVER_JAR
        import zipfile
        with zipfile.ZipFile(ROOT / SE_DRIVER_JAR) as jar:
            self.assertEqual(jar.read("META-INF/services/java.sql.Driver").decode().strip(), "io.rocepool.rapidsse.jdbc.Driver")

    def test_fleet_reads_the_window_in_one_query(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        db = SqliteConnection(Path(tmp.name) / "fleet.db")
        self.addCleanup(db.close)
        db.execute((ROOT / "sql/003_se_observer.sql").read_text())
        now = time.time_ns()
        roster = {f"U{u:02}": [f"A{a}" for a in range(5)] for u in range(50)}
        for i in range(3000):
            db.execute("INSERT INTO am_outbox_event VALUES (?,?,?,?,?,?,?,?,?,?,?,?)",
                       (str(i), "lab", f"U{i % 50:02}", f"A{i % 5}", "dev", "RUN", "r", "RUN_STARTED", "{}", "PENDING", now - i * 1_000_000, None))
        result = fleet.read(db, "lab", None, roster, now)
        self.assertEqual((len(result["events"]), result["queries"], result["partial"]), (3000, 1, False))
        with patch.object(fleet, "PAGE", 500):                      # a small page still finds every row
            result = fleet.read(db, "lab", None, roster, now)
        self.assertEqual((len(result["events"]), result["partial"]), (3000, False))
        self.assertGreater(result["queries"], 6)


if __name__ == "__main__":
    unittest.main()

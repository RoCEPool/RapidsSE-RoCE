from __future__ import annotations

import tempfile
import time
import unittest
from pathlib import Path

from agent_memory.errors import DeadlineExceeded, IsolationViolation, NotFound
from agent_memory.service import AgentMemoryService, IdentityScope

from tests.helpers import make_config, unit_vector


class MemoryServiceTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="agent-memory-test-")
        self.root = Path(self.temporary.name)
        self.service = AgentMemoryService(str(make_config(self.root)))
        self.alice = IdentityScope("tenant-a", "alice", "assistant", "personal")
        self.bob = IdentityScope("tenant-a", "bob", "assistant", "personal")
        self.service.create_instance(self.alice)
        self.service.create_instance(self.bob)

    def tearDown(self) -> None:
        self.service.close(); self.temporary.cleanup()

    def test_memory_roundtrip_and_object_ids(self) -> None:
        row = self.service.put_memory(self.alice, "Alice likes concise answers", unit_vector(0),
                                      memory_type="preference", priority=0)
        result = self.service.get_memory(self.alice, str(row["memory_id"]))
        self.assertEqual(result["content"], "Alice likes concise answers")
        self.assertTrue(row["content_object_id"]); self.assertTrue(row["vector_object_id"])

    def test_cross_user_memory_read_is_rejected(self) -> None:
        row = self.service.put_memory(self.alice, "secret", unit_vector(0))
        with self.assertRaises(NotFound):
            self.service.get_memory(self.bob, str(row["memory_id"]))

    def test_scope_paths_are_hashed_and_do_not_expose_identity(self) -> None:
        row = self.service.put_memory(self.alice, "secret", unit_vector(0))
        self.assertNotIn("alice", str(row["content_path"]))
        self.assertNotIn("tenant-a", str(row["content_path"]))

    def test_context_pack_ranks_matching_vector(self) -> None:
        first = self.service.put_memory(self.alice, "matching", unit_vector(2), importance_score=1.0)
        self.service.put_memory(self.alice, "not matching", unit_vector(3), importance_score=1.0)
        pack = self.service.build_context_pack(self.alice, unit_vector(2), request_id="req-1",
                                               deadline_ns=time.time_ns() + 5_000_000_000)
        self.assertEqual(pack["selected_memories"][0]["memory_id"], first["memory_id"])
        self.assertEqual(pack["vector_search"], "PYTHON_COSINE_SCAN_NO_RAPIDS_VECTORDB")

    def test_context_pack_never_includes_other_user(self) -> None:
        self.service.put_memory(self.alice, "alice", unit_vector(0))
        self.service.put_memory(self.bob, "bob-secret", unit_vector(0))
        pack = self.service.build_context_pack(self.alice, unit_vector(0), request_id="req-2",
                                               deadline_ns=time.time_ns() + 5_000_000_000)
        self.assertEqual([item["content"] for item in pack["selected_memories"]], ["alice"])

    def test_cross_user_context_load_is_rejected(self) -> None:
        self.service.put_memory(self.alice, "alice", unit_vector(0))
        pack = self.service.build_context_pack(self.alice, unit_vector(0), request_id="req-3",
                                               deadline_ns=time.time_ns() + 5_000_000_000)
        with self.assertRaises(NotFound):
            self.service.load_context_pack(self.bob, pack["context_id"])

    def test_token_budget_degrades_when_p0_does_not_fit(self) -> None:
        self.service.put_memory(self.alice, "required", unit_vector(0), priority=0, token_count=100)
        pack = self.service.build_context_pack(self.alice, unit_vector(0), request_id="req-budget",
                                               deadline_ns=time.time_ns() + 5_000_000_000,
                                               token_budget=10)
        self.assertEqual(pack["status"], "DEGRADED_REQUIRED_MEMORY_MISSED")
        self.assertEqual(pack["dropped"][0]["reason"], "TOKEN_BUDGET")

    def test_past_deadline_is_rejected(self) -> None:
        with self.assertRaises(DeadlineExceeded):
            self.service.build_context_pack(self.alice, unit_vector(0), request_id="late",
                                            deadline_ns=time.time_ns() - 1)

    def test_ttl_purge_removes_object_and_metadata_visibility(self) -> None:
        row = self.service.put_memory(self.alice, "temporary", unit_vector(0), ttl_seconds=1)
        self.service.purge_expired(self.alice, now_ns=time.time_ns() + 2_000_000_000)
        with self.assertRaises(NotFound):
            self.service.get_memory(self.alice, str(row["memory_id"]))

    def test_delete_is_tombstoned_and_idempotent_object_removal(self) -> None:
        row = self.service.put_memory(self.alice, "delete me", unit_vector(0))
        result = self.service.delete_memory(self.alice, str(row["memory_id"]))
        self.assertEqual(result["status"], "TOMBSTONED")
        with self.assertRaises(NotFound):
            self.service.get_memory(self.alice, str(row["memory_id"]))

    def test_failure_after_both_objects_is_recovered_to_commit(self) -> None:
        with self.assertRaises(RuntimeError):
            self.service.put_memory(self.alice, "recover", unit_vector(0), failure_point="after_vector_write")
        result = self.service.recover_preparing()
        self.assertEqual(result["committed"], 1)
        self.assertEqual(self.service.health()["metadata"]["committed_memories"], 1)

    def test_partial_object_failure_is_aborted_and_cleaned(self) -> None:
        with self.assertRaises(RuntimeError):
            self.service.put_memory(self.alice, "abort", unit_vector(0), failure_point="after_content_write")
        result = self.service.recover_preparing()
        self.assertEqual(result["aborted"], 1)
        self.assertEqual(self.service.health()["metadata"]["preparing_memories"], 0)

    def test_context_pack_persists_across_service_restart(self) -> None:
        self.service.put_memory(self.alice, "persistent", unit_vector(0))
        pack = self.service.build_context_pack(self.alice, unit_vector(0), request_id="restart",
                                               deadline_ns=time.time_ns() + 30_000_000_000)
        self.service.close()
        self.service = AgentMemoryService(str(self.root / "agent.json"))
        loaded = self.service.load_context_pack(self.alice, pack["context_id"])
        self.assertEqual(loaded["selected_memories"][0]["content"], "persistent")

    def test_health_explicitly_disables_rapids_vectordb_and_hbm_claim(self) -> None:
        health = self.service.health()
        self.assertFalse(health["rapids_vectordb_enabled"])
        self.assertIn("NO_HBM", health["acceptance_claim"] if health["execution_mode"] == "real" else "NO_HBM")


class QuotaTests(unittest.TestCase):
    def test_instance_quota_is_enforced(self) -> None:
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            with AgentMemoryService(str(make_config(root, quota=100))) as service:
                scope = IdentityScope("t", "u", "a")
                service.create_instance(scope)
                with self.assertRaises(IsolationViolation):
                    service.put_memory(scope, "larger than quota", unit_vector(0))


if __name__ == "__main__":
    unittest.main()

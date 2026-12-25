from __future__ import annotations

import json
import tempfile
import time
import unittest
from pathlib import Path

from agent_memory.errors import IsolationViolation, NotFound
from agent_memory.object_store import encode_vector
from agent_memory.service import ALLOWED_MEMORY_TYPES, AgentMemoryService, IdentityScope

from tests.helpers import make_config, unit_vector


class AlwaysFailProvider:
    def deliver(self, item):
        raise RuntimeError(f"injected delivery failure for {item.job_id}")


class MemoryFabricClosureTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="memory-fabric-closure-")
        self.root = Path(self.temporary.name)
        self.service = AgentMemoryService(str(make_config(self.root)))
        self.alice = IdentityScope("tenant", "alice", "assistant", "personal")
        self.bob = IdentityScope("tenant", "bob", "assistant", "personal")
        self.service.create_instance(self.alice)
        self.service.create_instance(self.bob)

    def tearDown(self) -> None:
        self.service.close()
        self.temporary.cleanup()

    def _chain(self, scope: IdentityScope, context_id: str, label: str = "one"):
        self.service.put_memory(scope, f"history-{label}", unit_vector(0), memory_type="episodic", priority=0)
        kv = self.service.put_prefix_kv(scope, context_id, "model-a", f"prefix-{label}", b"prefix-kv")
        pack = self.service.build_context_pack(
            scope, unit_vector(0), request_id=f"request-{label}", deadline_ns=time.time_ns() + 10_000_000_000,
            context_id=context_id, prompt=f"prompt-{label}", model_id="model-a", prefix_kv_id=str(kv["kv_id"]),
            target_gpu="SIM-GPU-0",
        )
        job = self.service.enqueue_delivery(scope, context_id, target_gpu="SIM-GPU-0", priority=0)
        return kv, pack, job

    def test_kv_roundtrip_and_cross_user_isolation(self) -> None:
        kv = self.service.put_prefix_kv(self.alice, "ctx", "model", "hash", b"private-kv")
        self.assertEqual(self.service.get_prefix_kv(self.alice, str(kv["kv_id"]))["payload"], b"private-kv")
        with self.assertRaises(NotFound):
            self.service.get_prefix_kv(self.bob, str(kv["kv_id"]))

    def test_context_rejects_kv_from_other_context_or_model(self) -> None:
        kv = self.service.put_prefix_kv(self.alice, "ctx-a", "model-a", "hash", b"kv")
        with self.assertRaises(IsolationViolation):
            self.service.build_context_pack(
                self.alice, unit_vector(0), request_id="r", deadline_ns=time.time_ns() + 1_000_000_000,
                context_id="ctx-b", model_id="model-a", prefix_kv_id=str(kv["kv_id"]),
            )

    def test_continuous_context_chain_closes_at_gpu_receipt(self) -> None:
        kv, pack, job = self._chain(self.alice, "ctx-chain")
        result = self.service.process_next_delivery()
        self.assertEqual(result["status"], "CONSUMED")
        self.assertTrue(result["verification"]["closed_loop"])
        self.assertEqual(pack["prefix_kv"]["kv_object_id"], kv["kv_object_id"])
        self.assertEqual(self.service.verify_consumption_closure(
            self.alice, "ctx-chain", str(job["job_id"]))["status"], "PASS")

    def test_late_delivery_is_recorded_but_does_not_abort_pipeline(self) -> None:
        self.service.put_memory(self.alice, "late", unit_vector(0))
        pack = self.service.build_context_pack(
            self.alice, unit_vector(0), request_id="late", deadline_ns=time.time_ns() + 3_000_000,
            context_id="ctx-late", prompt="late", model_id="model",
        )
        self.service.enqueue_delivery(self.alice, pack["context_id"], target_gpu="SIM-GPU")
        time.sleep(0.01)
        result = self.service.process_next_delivery()
        self.assertEqual(result["status"], "CONSUMED")
        self.assertFalse(result["deadline_met"])
        self.assertTrue(result["continued"])

    def test_crash_recovery_preserves_memory_content_and_vector_ids(self) -> None:
        with self.assertRaises(RuntimeError):
            self.service.put_memory(self.alice, "recover", unit_vector(0), failure_point="after_vector_write")
        preparing = self.service.metadata.list_preparing()
        before = preparing[0]
        content_id = self.service.objects.stat(str(before["content_path"]))["object_id"]
        vector_id = self.service.objects.stat(str(before["vector_path"]))["object_id"]
        recovery = self.service.recover_preparing()
        after = self.service.metadata.get_memory(self.alice.key(), str(before["memory_id"]))
        self.assertEqual(after["memory_id"], before["memory_id"])
        self.assertEqual(after["content_object_id"], content_id)
        self.assertEqual(after["vector_object_id"], vector_id)
        self.assertTrue(recovery["id_consistency"][0]["consistent"])

    def test_inflight_delivery_is_requeued_after_recovery(self) -> None:
        _, _, job = self._chain(self.alice, "ctx-recover")
        claimed = self.service.metadata.claim_next_delivery()
        self.assertEqual(claimed["job_id"], job["job_id"])
        recovery = self.service.recover_preparing()
        self.assertEqual(recovery["delivery"]["requeued"], 1)
        self.assertEqual(self.service.process_next_delivery()["status"], "CONSUMED")

    def test_retry_exhaustion_isolates_one_job_and_next_job_continues(self) -> None:
        self._chain(self.alice, "ctx-fail")
        self._chain(self.bob, "ctx-next")
        original = self.service.delivery
        self.service.delivery = AlwaysFailProvider()
        first = self.service.process_next_delivery()
        second = self.service.process_next_delivery()
        third = self.service.process_next_delivery()
        self.assertEqual(first["status"], "RETRY_SCHEDULED")
        self.assertEqual(second["status"], "RETRY_SCHEDULED")
        self.assertEqual(third["status"], "ISOLATED_RETRY_EXHAUSTED")
        self.service.delivery = original
        self.assertEqual(self.service.process_next_delivery()["status"], "CONSUMED")

    def test_receipt_is_scoped_and_not_visible_to_other_user(self) -> None:
        _, _, job = self._chain(self.alice, "ctx-receipt")
        self.service.process_next_delivery()
        with self.assertRaises(NotFound):
            self.service.metadata.get_receipt(self.bob.key(), str(job["job_id"]))

    def test_vector_object_replacement_is_detected(self) -> None:
        row = self.service.put_memory(self.alice, "protected", unit_vector(0))
        self.service.objects.write(str(row["vector_path"]), encode_vector(unit_vector(1), 1536))
        with self.assertRaises(IsolationViolation):
            self.service.build_context_pack(
                self.alice, unit_vector(0), request_id="tamper", deadline_ns=time.time_ns() + 1_000_000_000,
            )

    def test_all_five_memory_types_roundtrip(self) -> None:
        for index, memory_type in enumerate(sorted(ALLOWED_MEMORY_TYPES)):
            row = self.service.put_memory(self.alice, memory_type, unit_vector(index), memory_type=memory_type)
            self.assertEqual(self.service.get_memory(self.alice, str(row["memory_id"]))["content"], memory_type)

    def test_deadline_queue_orders_deadline_then_priority(self) -> None:
        self.service.put_memory(self.alice, "queue", unit_vector(0))
        now = time.time_ns()
        late = self.service.build_context_pack(self.alice, unit_vector(0), request_id="later",
                                               deadline_ns=now + 9_000_000_000, context_id="later")
        early = self.service.build_context_pack(self.alice, unit_vector(0), request_id="earlier",
                                                deadline_ns=now + 8_000_000_000, context_id="earlier")
        self.service.enqueue_delivery(self.alice, late["context_id"], target_gpu="SIM", priority=0)
        self.service.enqueue_delivery(self.alice, early["context_id"], target_gpu="SIM", priority=3)
        claimed = self.service.metadata.claim_next_delivery()
        self.assertEqual(claimed["context_id"], "earlier")

    def test_simulation_receipt_cannot_claim_real_gpu(self) -> None:
        _, _, _ = self._chain(self.alice, "ctx-sim")
        result = self.service.process_next_delivery()
        path = Path(result["receipt"]["raw_evidence_path"])
        raw = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(raw["execution_mode"], "simulation")
        self.assertEqual(raw["acceptance_claim"], "SIMULATION_ONLY_NOT_REAL_GPU_EVIDENCE")


if __name__ == "__main__":
    unittest.main()

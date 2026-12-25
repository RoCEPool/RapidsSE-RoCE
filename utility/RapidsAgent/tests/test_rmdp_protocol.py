from __future__ import annotations

import hashlib
import hmac
import json
import tempfile
import time
import unittest
from pathlib import Path

from agent_memory.delivery import (DeliveryInput, provider_attestation_payload,
                                   verify_real_provider_signature)
from agent_memory.errors import (ProtocolExpired, ProtocolViolation, RealProviderRequired,
                                 ReplayDetected)
from agent_memory.rmdp import STAGES, sha256_json
from agent_memory.service import AgentMemoryService, IdentityScope
from tests.helpers import make_config, unit_vector


class RmdpProtocolTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="rmdp-protocol-")
        self.root = Path(self.temporary.name)
        self.config_path = make_config(self.root)
        self.service = AgentMemoryService(str(self.config_path))
        self.alice = IdentityScope("tenant", "alice", "assistant", "personal")
        self.bob = IdentityScope("tenant", "bob", "assistant", "personal")
        self.service.create_instance(self.alice)
        self.service.create_instance(self.bob)

    def tearDown(self) -> None:
        self.service.close()
        self.temporary.cleanup()

    def _build(self, context_id: str = "ctx", *, target_gpu: str | None = "SIM-GPU-0"):
        self.service.put_memory(self.alice, "protected history", unit_vector(0), priority=0)
        return self.service.build_context_pack(
            self.alice, unit_vector(0), request_id="request-" + context_id,
            deadline_ns=time.time_ns() + 10_000_000_000, context_id=context_id,
            prompt="protected prompt", model_id="Qwen3-70B", target_gpu=target_gpu)

    def _enqueued(self, context_id: str = "ctx"):
        pack = self._build(context_id)
        job = self.service.enqueue_delivery(self.alice, context_id, target_gpu="SIM-GPU-0")
        return pack, job

    def _provider_result(self, pack: dict, job: dict) -> dict:
        record = self.service.metadata.get_context_pack(self.alice.key(), pack["context_id"])
        pack_bytes = self.service.objects.read(str(record["pack_path"]))
        binding = self.service.rmdp.delivery_binding(
            pack["rmdp"]["closure_id"], scope=self.alice.__dict__,
            context_id=pack["context_id"], request_id=pack["request_id"],
            job_id=str(job["job_id"]))
        return self.service.delivery.deliver(DeliveryInput(
            scope=self.alice.__dict__, job_id=str(job["job_id"]), context_id=pack["context_id"],
            request_id=pack["request_id"], target_gpu="SIM-GPU-0",
            deadline_ns=int(pack["deadline_ns"]), pack_object_id=str(pack["pack_object_id"]),
            kv_id=None, kv_object_id=None, payload=pack_bytes,
            rmdp_closure_id=binding["closure_id"], rmdp_ticket_hash=binding["ticket_hash"],
            rmdp_challenge=binding["challenge"]))

    def _commit(self, pack: dict, job: dict, result: dict) -> dict:
        return self.service.rmdp.commit_delivery_stages(
            pack["rmdp"]["closure_id"], scope=self.alice.__dict__,
            context_id=pack["context_id"], request_id=pack["request_id"],
            job_id=str(job["job_id"]), target_gpu="SIM-GPU-0",
            pack_object_id=str(pack["pack_object_id"]), result=result)

    def test_happy_path_has_all_signed_stages_and_closes(self) -> None:
        pack, _ = self._enqueued("happy")
        result = self.service.process_next_delivery()
        self.assertEqual(result["status"], "CONSUMED")
        protocol = result["verification"]["rmdp"]
        self.assertTrue(protocol["closed_loop"])
        ledger = json.loads(self.service.rmdp.ledger_path(pack["rmdp"]["closure_id"]).read_text())
        self.assertEqual([item["stage"] for item in ledger["receipts"]], list(STAGES))
        self.assertTrue(all(len(item["signature"]) == 64 for item in ledger["receipts"]))

    def test_signed_ticket_is_bound_to_manifest_and_pack(self) -> None:
        pack = self._build("ticket")
        ticket = pack["rmdp"]["ticket"]
        self.assertEqual(ticket["manifest_root"], pack["rmdp"]["manifest_root"])
        self.assertEqual(hashlib.sha256(json.dumps(ticket, ensure_ascii=False, sort_keys=True,
                                                   separators=(",", ":")).encode()).hexdigest(),
                         pack["rmdp"]["ticket_hash"])
        self.assertEqual(self.service.load_context_pack(self.alice, "ticket")["rmdp"]["closure_id"],
                         ticket["closure_id"])

    def test_duplicate_delivery_reservation_is_replay(self) -> None:
        self._enqueued("replay")
        with self.assertRaises(ReplayDetected):
            self.service.enqueue_delivery(self.alice, "replay", target_gpu="SIM-GPU-0")

    def test_target_gpu_is_bound_by_signed_ticket(self) -> None:
        self._build("gpu-bound", target_gpu="SIM-GPU-0")
        with self.assertRaises(ProtocolViolation):
            self.service.enqueue_delivery(self.alice, "gpu-bound", target_gpu="SIM-GPU-9")

    def test_cross_user_chain_verification_is_rejected(self) -> None:
        pack = self._build("scope")
        with self.assertRaises(ProtocolViolation):
            self.service.rmdp.verify_chain(pack["rmdp"]["closure_id"],
                                           expected_scope=self.bob.__dict__)

    def test_context_substitution_is_rejected(self) -> None:
        pack = self._build("context")
        with self.assertRaises(ProtocolViolation):
            self.service.rmdp.verify_chain(pack["rmdp"]["closure_id"],
                                           expected_scope=self.alice.__dict__,
                                           expected_context_id="different")

    def test_ticket_tamper_is_detected(self) -> None:
        pack = self._build("ticket-tamper")
        path = self.service.rmdp.ledger_path(pack["rmdp"]["closure_id"])
        ledger = json.loads(path.read_text())
        ledger["ticket"]["request_id"] = "forged"
        path.write_text(json.dumps(ledger))
        with self.assertRaises(ProtocolViolation):
            self.service.rmdp.verify_chain(pack["rmdp"]["closure_id"])

    def test_receipt_hash_chain_tamper_is_detected(self) -> None:
        pack = self._build("hash-tamper")
        path = self.service.rmdp.ledger_path(pack["rmdp"]["closure_id"])
        ledger = json.loads(path.read_text())
        ledger["receipts"][1]["previous_receipt_hash"] = "0" * 64
        path.write_text(json.dumps(ledger))
        with self.assertRaises(ProtocolViolation):
            self.service.rmdp.verify_chain(pack["rmdp"]["closure_id"])

    def test_out_of_order_stage_is_rejected(self) -> None:
        pack = self._build("order")
        with self.assertRaises(ReplayDetected):
            self.service.rmdp.transition_context(
                pack["rmdp"]["closure_id"], "DB_COMMITTED", scope=self.alice.__dict__,
                context_id="order", request_id="request-order",
                evidence={"metadata_provider": "sqlite_simulation", "outbox_event_id": "again"})

    def test_simulation_cannot_present_real_attestation(self) -> None:
        pack, job = self._enqueued("attestation")
        result = self._provider_result(pack, job)
        result["provider_attestation"] = "REAL_SSD_DRAM_HBM_GPU"
        with self.assertRaises(ProtocolViolation):
            self._commit(pack, job, result)

    def test_real_provider_signature_detects_endpoint_evidence_tamper(self) -> None:
        key = b"provider-key-is-at-least-32-bytes-long"
        result = {"execution_mode": "real", "provider_attestation": "REAL_SSD_DRAM_HBM_GPU",
                  "rmdp_closure_id": "a" * 32, "rmdp_ticket_hash": "b" * 64,
                  "rmdp_challenge": "c" * 64, "scope": self.alice.__dict__, "job_id": "job",
                  "context_id": "ctx", "request_id": "req", "pack_object_id": "object",
                  "gpu_uuid": "GPU-0", "bytes": 128, "checksum": "d" * 64,
                  "dram_buffer_id": "dram", "hbm_allocation_id": "hbm",
                  "ssd_read_at_ns": 1, "dram_ready_at_ns": 2, "hbm_commit_at_ns": 3,
                  "consumed_at_ns": 4, "vllm_counter_start": 7, "vllm_counter_end": 8,
                  "raw_evidence_path": "/evidence/receipt.json"}
        result["provider_attestation_signature"] = hmac.new(
            key, provider_attestation_payload(result), hashlib.sha256).hexdigest()
        verify_real_provider_signature(result, key)
        result["gpu_uuid"] = "GPU-ATTACKER"
        with self.assertRaises(RealProviderRequired):
            verify_real_provider_signature(result, key)

    def test_nonadvancing_vllm_counter_is_rejected_atomically(self) -> None:
        pack, job = self._enqueued("counter")
        result = self._provider_result(pack, job)
        result["vllm_counter_end"] = result["vllm_counter_start"]
        with self.assertRaises(ProtocolViolation):
            self._commit(pack, job, result)
        self.assertEqual(self.service.rmdp.status(pack["rmdp"]["closure_id"])["current_state"],
                         "CONTEXT_READY")

    def test_invalid_checksum_is_rejected_atomically(self) -> None:
        pack, job = self._enqueued("checksum")
        result = self._provider_result(pack, job)
        result["checksum"] = "not-a-sha256"
        with self.assertRaises(ProtocolViolation):
            self._commit(pack, job, result)
        self.assertEqual(self.service.rmdp.status(pack["rmdp"]["closure_id"])["stages_completed"], 3)

    def test_expired_unfinished_ticket_is_rejected(self) -> None:
        ticket = self.service.rmdp.issue(
            scope=self.alice.__dict__, context_id="expired", request_id="expired-request",
            deadline_ns=time.time_ns() + 1_000_000_000, target_gpu=None,
            manifest={"context_id": "expired"})
        path = self.service.rmdp.ledger_path(ticket["closure_id"])
        ledger = json.loads(path.read_text())
        claims = {key: value for key, value in ledger["ticket"].items() if key != "signature"}
        claims["expires_at_ns"] = time.time_ns() - 1
        expired_ticket = {**claims, "signature": self.service.rmdp._sign("ticket", claims)}
        ledger["ticket"] = expired_ticket
        ledger["ticket_hash"] = sha256_json(expired_ticket)
        ledger["last_receipt_hash"] = ledger["ticket_hash"]
        self.service.rmdp._write(ledger)
        with self.assertRaises(ProtocolExpired):
            self.service.rmdp.transition_context(
                ticket["closure_id"], "DB_COMMITTED", scope=self.alice.__dict__,
                context_id="expired", request_id="expired-request",
                evidence={"metadata_provider": "sqlite_simulation", "outbox_event_id": "event"})

    def test_restart_preserves_key_and_verifies_incomplete_chain(self) -> None:
        pack = self._build("restart")
        key_id = self.service.rmdp.key_id
        self.service.close()
        self.service = AgentMemoryService(str(self.config_path))
        self.assertEqual(self.service.rmdp.key_id, key_id)
        status = self.service.rmdp.verify_chain(pack["rmdp"]["closure_id"],
                                                expected_scope=self.alice.__dict__)
        self.assertEqual(status["current_state"], "CONTEXT_READY")

    def test_enqueue_recovers_only_sealed_pack_metadata_commit_window(self) -> None:
        pack = self._build("ready-recovery")
        path = self.service.rmdp.ledger_path(pack["rmdp"]["closure_id"])
        ledger = json.loads(path.read_text())
        self.assertEqual(ledger["receipts"][-1]["stage"], "CONTEXT_READY")
        ledger["receipts"].pop()
        ledger["current_state"] = "OBJECTS_SEALED"
        ledger["next_sequence"] = 3
        ledger["last_receipt_hash"] = sha256_json(ledger["receipts"][-1])
        self.service.rmdp._write(ledger)

        job = self.service.enqueue_delivery(
            self.alice, "ready-recovery", target_gpu="SIM-GPU-0")
        recovered = json.loads(path.read_text())
        self.assertEqual(recovered["current_state"], "CONTEXT_READY")
        self.assertEqual([item["stage"] for item in recovered["receipts"]],
                         list(STAGES[:3]))
        self.assertEqual(recovered["reserved_job_id"], job["job_id"])

    def test_gpu_stage_is_not_final_until_database_receipt_closes_e2e(self) -> None:
        pack, job = self._enqueued("final-gate")
        protocol = self._commit(pack, job, self._provider_result(pack, job))
        self.assertEqual(protocol["current_state"], "GPU_CONSUMED")
        self.assertFalse(protocol["closed_loop"])
        result = self.service.process_next_delivery()
        self.assertEqual(result["status"], "CONSUMED")
        self.assertTrue(result["verification"]["rmdp"]["closed_loop"])

    def test_empty_memory_selection_can_close_when_deadline_degrades(self) -> None:
        pack = self.service.build_context_pack(
            self.alice, unit_vector(0), request_id="empty-selection",
            deadline_ns=time.time_ns() + 1_000_000_000, context_id="empty-selection",
            prompt="prompt-only", model_id="Qwen3-70B", target_gpu="SIM-GPU-0")
        self.assertEqual(pack["selected_memories"], [])
        self.service.enqueue_delivery(self.alice, pack["context_id"], target_gpu="SIM-GPU-0")
        result = self.service.process_next_delivery()
        self.assertEqual(result["status"], "CONSUMED")
        self.assertTrue(result["verification"]["closed_loop"])


if __name__ == "__main__":
    unittest.main()

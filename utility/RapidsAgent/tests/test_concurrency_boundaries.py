from __future__ import annotations

import json
import tempfile
import time
import unittest
import uuid
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from agent_memory.errors import IsolationViolation
from agent_memory.service import AgentMemoryService, IdentityScope
from tests.helpers import make_config, unit_vector


class ConcurrencyBoundaryTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)

    def tearDown(self) -> None:
        self.temp.cleanup()

    def test_context_budget_accepts_one_meg_and_rejects_one_meg_plus_one(self) -> None:
        config = make_config(self.root)
        scope = IdentityScope("tenant", "user", "agent", "space")
        with AgentMemoryService(str(config)) as service:
            service.create_instance(scope)
            service.put_memory(scope, "boundary", unit_vector(0), token_count=1 << 20)
            pack = service.build_context_pack(
                scope, unit_vector(0), request_id="at-limit", context_id="at-limit",
                deadline_ns=time.time_ns() + 10_000_000_000, token_budget=1 << 20,
                model_id="Qwen3-70B",
            )
            self.assertEqual(pack["selected_tokens"], 1 << 20)
            with self.assertRaises(IsolationViolation):
                service.build_context_pack(
                    scope, unit_vector(0), request_id="over-limit", context_id="over-limit",
                    deadline_ns=time.time_ns() + 10_000_000_000, token_budget=(1 << 20) + 1,
                    model_id="Qwen3-70B",
                )

    def test_sibling_agents_can_reuse_context_name_without_cross_read(self) -> None:
        config = make_config(self.root)
        left = IdentityScope("tenant", "user", "agent-0", "space")
        right = IdentityScope("tenant", "user", "agent-1", "space")
        with AgentMemoryService(str(config)) as service:
            for scope in (left, right):
                service.create_instance(scope)
                service.put_memory(scope, scope.agent_id, unit_vector(0))
            left_pack = service.build_context_pack(
                left, unit_vector(0), request_id="left", context_id="shared-name",
                deadline_ns=time.time_ns() + 10_000_000_000,
            )
            right_pack = service.build_context_pack(
                right, unit_vector(0), request_id="right", context_id="shared-name",
                deadline_ns=time.time_ns() + 10_000_000_000,
            )
            self.assertNotEqual(left_pack["pack_object_id"], right_pack["pack_object_id"])
            self.assertEqual(service.load_context_pack(left, "shared-name")["request_id"], "left")
            self.assertEqual(service.load_context_pack(right, "shared-name")["request_id"], "right")

    def test_same_scope_context_id_cannot_overwrite_existing_pack(self) -> None:
        config = make_config(self.root)
        scope = IdentityScope("tenant", "user", "agent", "space")
        with AgentMemoryService(str(config)) as service:
            service.create_instance(scope)
            service.put_memory(scope, "data", unit_vector(0))
            first = service.build_context_pack(
                scope, unit_vector(0), request_id="first", context_id="fixed",
                deadline_ns=time.time_ns() + 10_000_000_000,
            )
            with self.assertRaises(IsolationViolation):
                service.build_context_pack(
                    scope, unit_vector(0), request_id="second", context_id="fixed",
                    deadline_ns=time.time_ns() + 10_000_000_000,
                )
            self.assertEqual(service.load_context_pack(scope, "fixed")["pack_object_id"],
                             first["pack_object_id"])

    def test_concurrent_deterministic_kv_put_is_idempotent(self) -> None:
        config = make_config(self.root)
        scope = IdentityScope("tenant", "user", "agent", "space")
        with AgentMemoryService(str(config)) as service:
            service.create_instance(scope)
            with ThreadPoolExecutor(max_workers=16) as pool:
                rows = list(pool.map(lambda _: service.put_prefix_kv(
                    scope, "ctx", "Qwen3-70B", "prefix", b"same-payload"), range(32)))
            self.assertEqual(len({row["kv_id"] for row in rows}), 1)
            self.assertEqual(len({row["kv_object_id"] for row in rows}), 1)

    def test_concurrent_preparing_reservations_do_not_overcommit_quota(self) -> None:
        config = make_config(self.root, quota=7500)
        scope = IdentityScope("tenant", "user", "agent", "space")
        with AgentMemoryService(str(config)) as service:
            service.create_instance(scope)

            def reserve(_: int) -> bool:
                created = time.time_ns()
                memory_id = uuid.uuid4().hex
                try:
                    service.metadata.prepare_memory(scope.key(), {
                        "memory_id": memory_id, "session_id": None, "context_id": None,
                        "memory_type": "semantic", "priority": 1,
                        "content_path": f"/content/{memory_id}", "vector_path": f"/vector/{memory_id}",
                        "vector_dimensions": 1536, "token_count": 1, "byte_count": 5000,
                        "importance_score": 1.0, "permission_scope": "private",
                        "created_at_ns": created, "expires_at_ns": None,
                    })
                    return True
                except IsolationViolation:
                    return False

            with ThreadPoolExecutor(max_workers=8) as pool:
                accepted = list(pool.map(reserve, range(16)))
            self.assertEqual(sum(accepted), 1)

    def test_queue_capacity_is_atomic_under_concurrent_enqueue(self) -> None:
        config_path = make_config(self.root)
        payload = json.loads(config_path.read_text(encoding="utf-8"))
        payload["delivery"]["queue_capacity"] = 8
        payload["delivery"]["high_watermark"] = 6
        config_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        scope = IdentityScope("tenant", "user", "agent", "space")
        with AgentMemoryService(str(config_path)) as service:
            service.create_instance(scope)
            service.put_memory(scope, "queue", unit_vector(0))
            contexts = []
            for index in range(20):
                contexts.append(service.build_context_pack(
                    scope, unit_vector(0), request_id=f"request-{index}", context_id=f"context-{index}",
                    deadline_ns=time.time_ns() + 30_000_000_000,
                )["context_id"])

            def enqueue(context_id: str) -> bool:
                try:
                    service.enqueue_delivery(scope, context_id, target_gpu="SIM-GPU")
                    return True
                except IsolationViolation:
                    return False

            with ThreadPoolExecutor(max_workers=20) as pool:
                accepted = list(pool.map(enqueue, contexts))
            self.assertEqual(sum(accepted), 8)
            self.assertEqual(service.metadata.health()["active_delivery_jobs"], 8)


if __name__ == "__main__":
    unittest.main()

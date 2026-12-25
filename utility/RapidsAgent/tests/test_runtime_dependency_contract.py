from __future__ import annotations

import json
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

from agent_memory.config import load_config
from agent_memory.errors import ConfigurationError, DependencyUnavailable
from agent_memory.object_store import RagssdAgentObjectStore
from agent_memory.service import AgentMemoryService, IdentityScope

from tests.helpers import make_config, unit_vector


class RuntimeDependencyContractTests(unittest.TestCase):
    def test_config_requires_explicit_ragssd_provider(self) -> None:
        with tempfile.TemporaryDirectory() as name:
            path = make_config(Path(name)); payload = json.loads(path.read_text())
            del payload["object_store"]["provider"]; path.write_text(json.dumps(payload))
            with self.assertRaises(ConfigurationError): load_config(path)

    def test_sefs_is_reserved_and_cannot_impersonate_ragssd(self) -> None:
        with tempfile.TemporaryDirectory() as name:
            path = make_config(Path(name)); payload = json.loads(path.read_text())
            payload["object_store"]["provider"] = "sefs"; path.write_text(json.dumps(payload))
            with self.assertRaisesRegex(ConfigurationError, "reserved"): load_config(path)

    def test_startup_fails_closed_when_ragssd_probe_fails(self) -> None:
        with tempfile.TemporaryDirectory() as name:
            path = make_config(Path(name))
            with mock.patch.object(RagssdAgentObjectStore, "assert_available",
                                   side_effect=RuntimeError("injected RAGSSD outage")):
                with self.assertRaisesRegex(DependencyUnavailable, "STARTUP blocked"):
                    AgentMemoryService(str(path))

    def test_metadata_database_loss_blocks_write_and_recovery_resumes(self) -> None:
        with tempfile.TemporaryDirectory() as name, AgentMemoryService(str(make_config(Path(name)))) as service:
            scope = IdentityScope("tenant", "user", "agent")
            original = service.metadata.assert_available
            service.metadata.assert_available = lambda: (_ for _ in ()).throw(RuntimeError("db down"))
            with self.assertRaises(DependencyUnavailable): service.create_instance(scope)
            service.metadata.assert_available = original
            self.assertEqual(service.create_instance(scope)["status"], "ACTIVE")
            self.assertEqual(service.dependencies.status()["status"], "READY")

    def test_ragssd_loss_blocks_context_and_no_metadata_is_published(self) -> None:
        with tempfile.TemporaryDirectory() as name, AgentMemoryService(str(make_config(Path(name)))) as service:
            scope = IdentityScope("tenant", "user", "agent"); service.create_instance(scope)
            service.put_memory(scope, "content", unit_vector(), token_count=2)
            for volume in ("ssd0", "ssd1"): service.objects.filesystem.array.mark_offline(volume)
            with self.assertRaises(DependencyUnavailable):
                service.build_context_pack(scope, unit_vector(), request_id="r", context_id="c",
                                           deadline_ns=time.time_ns() + 60_000_000_000)
            self.assertIsNone(service.metadata.get_context_pack(scope.key(), "c", required=False))

    def test_delivery_waits_while_ragssd_is_down_then_consumes_after_recovery(self) -> None:
        with tempfile.TemporaryDirectory() as name, AgentMemoryService(str(make_config(Path(name)))) as service:
            scope = IdentityScope("tenant", "user", "agent"); service.create_instance(scope)
            service.put_memory(scope, "content", unit_vector(), token_count=2)
            pack = service.build_context_pack(scope, unit_vector(), request_id="r", context_id="c",
                                              deadline_ns=time.time_ns() + 60_000_000_000)
            service.enqueue_delivery(scope, pack["context_id"], target_gpu="SIM")
            for volume in ("ssd0", "ssd1"): service.objects.filesystem.array.mark_offline(volume)
            self.assertEqual(service.process_next_delivery()["status"], "DEPENDENCY_BLOCKED")
            for volume in ("ssd0", "ssd1"): service.objects.filesystem.array.mark_offline(volume, False)
            self.assertEqual(service.process_next_delivery()["status"], "CONSUMED")
            status = service.dependencies.status()
            self.assertEqual(status["status"], "READY")
            self.assertIn("sefs", status["reserved_future_object_store_providers"])

    def test_pack_state_eof_divergence_blocks_runtime(self) -> None:
        with tempfile.TemporaryDirectory() as name, AgentMemoryService(str(make_config(Path(name)))) as service:
            pack = Path(name) / "ssd0/packs/pack-0000000000000001.dat"
            with pack.open("ab") as stream:
                stream.write(b"corrupt-tail")
            with self.assertRaisesRegex(DependencyUnavailable, "RAGSSD"):
                service.create_instance(IdentityScope("tenant", "user", "agent"))


if __name__ == "__main__":
    unittest.main()

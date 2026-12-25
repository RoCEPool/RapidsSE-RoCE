from __future__ import annotations
import json, tempfile, unittest
from pathlib import Path
from workspace_integration.config import load_workspace_config
from workspace_integration.errors import AdmissionDenied, IdentityViolation
from workspace_integration.identity import IdentityChain
from workspace_integration.kubernetes import render_policy_bundle
from workspace_integration.orchestrator import WorkspaceOrchestrator
from workspace_integration.providers import SimulationProvider
from agent_memory.workspace_gateway import BindingRegistry

def config_file(root: Path) -> Path:
    path = root / "workspace.json"
    payload = json.loads((Path(__file__).parents[1] / "configs/workspace-integration.simulation.json").read_text())
    payload["evidence"]["root"] = str(root / "evidence")
    path.write_text(json.dumps(payload), encoding="utf-8")
    return path

class FailingRuntime:
    def probe(self): return {"status": "READY"}
    def bind(self, *_): raise RuntimeError("binding failed")

class FakeDependencies:
    def assert_ready(self, node): return {"status":"READY","node":node}
class FakeMetadata:
    def get_instance(self, scope): return {"status":"ACTIVE","scope":scope}
class FakeEvidence:
    def __init__(self): self.events=[]
    def append(self, event, **fields): self.events.append((event,fields))
class FakeCoreService:
    def __init__(self):
        self.dependencies=FakeDependencies(); self.metadata=FakeMetadata(); self.evidence=FakeEvidence()

class WorkspaceIntegrationTests(unittest.TestCase):
    def test_independent_module_boundary(self):
        value = json.loads((Path(__file__).parents[1] / "workspace-kit/MODULE_BOUNDARY.json").read_text())
        self.assertEqual(2, len(value["modules"]))
        self.assertTrue(all(x["independently_installable"] for x in value["modules"]))

    def test_provision_stop_delete_closure(self):
        with tempfile.TemporaryDirectory() as tmp:
            engine = WorkspaceOrchestrator(load_workspace_config(config_file(Path(tmp))))
            result = engine.provision(IdentityChain("factory-a", "user-01", "quality-agent", "memory-main"))
            self.assertEqual("RUNNING", result["status"])
            self.assertEqual("STOPPED", engine.stop(result["workspace_id"])["state"])
            self.assertEqual("DELETED", engine.delete(result["workspace_id"])["state"])

    def test_runtime_failure_rolls_back_workspace(self):
        with tempfile.TemporaryDirectory() as tmp:
            cfg = load_workspace_config(config_file(Path(tmp))); provider = SimulationProvider()
            engine = WorkspaceOrchestrator(cfg, provider=provider, runtime=FailingRuntime())
            with self.assertRaises(RuntimeError):
                engine.provision(IdentityChain("factory-a", "user-01", "agent-1", "memory-1"))
            self.assertEqual({}, provider.items)

    def test_identity_escape_rejected(self):
        with self.assertRaises(IdentityViolation):
            IdentityChain("factory-a", "../user-b", "agent-1", "memory-1").validate()

    def test_kubernetes_policy_is_fail_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            cfg = load_workspace_config(config_file(Path(tmp)))
            bundle = render_policy_bundle(cfg, IdentityChain("factory-a", "user-01", "agent-1", "memory-1"))
            self.assertEqual(["Namespace", "ResourceQuota", "NetworkPolicy", "ServiceAccount"], [x["kind"] for x in bundle])
            self.assertFalse(bundle[-1]["automountServiceAccountToken"])

    def test_unapproved_profile_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            cfg = load_workspace_config(config_file(Path(tmp)))
            with self.assertRaises(AdmissionDenied):
                WorkspaceOrchestrator(cfg).provision(IdentityChain("factory-a", "user-01", "agent-1", "memory-1"), "unknown")

    def test_runtime_gateway_binding_is_durable_and_scope_locked(self):
        with tempfile.TemporaryDirectory() as tmp:
            state=Path(tmp)/"bindings.json"; service=FakeCoreService(); first=BindingRegistry(service,state)
            body={"tenant_id":"factory-a","user_id":"user-01","agent_id":"agent-1","memory_id":"memory-1","workspace_id":"ws-1","profile":"manufacturing-dev"}
            bound=first.bind(body); self.assertEqual("BOUND",bound["status"])
            restored=BindingRegistry(service,state); self.assertEqual(bound["binding_id"],restored.bind(body)["binding_id"])
            escaped={**body,"user_id":"user-02"}
            with self.assertRaises(PermissionError): restored.bind(escaped)
            self.assertEqual("REVOKED",restored.revoke(bound["binding_id"])["status"])

if __name__ == "__main__": unittest.main()

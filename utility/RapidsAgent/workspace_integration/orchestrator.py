from __future__ import annotations

import threading
from dataclasses import dataclass
from typing import Any

from .config import WorkspaceConfig
from .errors import AdmissionDenied
from .evidence import EvidenceLog
from .identity import IdentityChain
from .kubernetes import render_policy_bundle
from .providers import CoderProvider, RuntimeGateway, SimulationProvider, WorkspaceProvider


@dataclass
class WorkspaceBinding:
    workspace_id: str
    binding_id: str
    identity: IdentityChain
    profile: str
    state: str


class WorkspaceOrchestrator:
    """Fail-closed bridge between Coder workspaces and the independent Core."""

    def __init__(self, config: WorkspaceConfig, provider: WorkspaceProvider | None = None,
                 runtime: RuntimeGateway | None = None):
        self.config = config
        self.provider = provider or (SimulationProvider() if config.execution_mode == "simulation"
                                     else CoderProvider(config))
        self.runtime = runtime or RuntimeGateway(config)
        self.evidence = EvidenceLog(config.evidence_root)
        self._lock = threading.RLock()
        self._bindings: dict[str, WorkspaceBinding] = {}

    def probe(self) -> dict[str, Any]:
        if not self.config.enabled: raise AdmissionDenied("workspace integration is disabled")
        workspace = self.provider.probe(); runtime = self.runtime.probe()
        record = self.evidence.append("WORKSPACE_INTEGRATION_READY", workspace=workspace,
                                      runtime=runtime, execution_mode=self.config.execution_mode)
        return {"status": "READY", "workspace": workspace, "runtime": runtime,
                "evidence_sha256": record["sha256"]}

    def provision(self, identity: IdentityChain, profile: str | None = None) -> dict[str, Any]:
        identity.validate(); chosen = profile or self.config.default_profile
        if chosen not in self.config.allowed_profiles:
            raise AdmissionDenied(f"profile {chosen!r} is not allowed")
        with self._lock:
            self.probe()  # both modules must be READY before workspace creation
            policies = render_policy_bundle(self.config, identity)
            params = {"tenant_id": identity.tenant_id, "user_id": identity.user_id,
                      "agent_id": identity.agent_id, "memory_id": identity.memory_id,
                      "config_profile": chosen,
                      "kubernetes_namespace": policies[0]["metadata"]["name"]}
            workspace = self.provider.create(identity, chosen, params)
            workspace_id = str(workspace.get("workspace_id") or "")
            if not workspace_id: raise AdmissionDenied("provider did not return workspace_id")
            try:
                binding = self.runtime.bind(identity, workspace_id, chosen)
            except Exception:
                self.provider.delete(workspace_id)  # compensating action; no unbound workspace
                self.evidence.append("WORKSPACE_PROVISION_ROLLED_BACK", workspace_id=workspace_id,
                                     reason="runtime_binding_failed")
                raise
            item = WorkspaceBinding(workspace_id, str(binding["binding_id"]), identity, chosen, "RUNNING")
            self._bindings[workspace_id] = item
            ev = self.evidence.append("WORKSPACE_PROVISIONED", workspace_id=workspace_id,
                binding_id=item.binding_id, tenant_id=identity.tenant_id, user_id=identity.user_id,
                agent_id=identity.agent_id, memory_id=identity.memory_id, profile=chosen,
                policy_kinds=[p["kind"] for p in policies])
            return {"status": "RUNNING", "workspace_id": workspace_id,
                    "binding_id": item.binding_id, "profile": chosen,
                    "policy_bundle": policies, "evidence_sha256": ev["sha256"]}

    def stop(self, workspace_id: str) -> dict[str, Any]:
        with self._lock:
            item = self._bindings.get(workspace_id)
            if not item: raise AdmissionDenied("workspace is not owned by this orchestrator")
            result = self.provider.stop(workspace_id); item.state = "STOPPED"
            self.evidence.append("WORKSPACE_STOPPED", workspace_id=workspace_id,
                                 binding_id=item.binding_id)
            return result

    def delete(self, workspace_id: str) -> dict[str, Any]:
        with self._lock:
            item = self._bindings.get(workspace_id)
            if not item: raise AdmissionDenied("workspace is not owned by this orchestrator")
            revoked = self.runtime.revoke(item.binding_id)
            if revoked.get("status") != "REVOKED":
                raise AdmissionDenied("runtime binding revocation was not confirmed")
            result = self.provider.delete(workspace_id)
            del self._bindings[workspace_id]
            self.evidence.append("WORKSPACE_DELETED", workspace_id=workspace_id,
                                 binding_id=item.binding_id, runtime_revoked=True)
            return result

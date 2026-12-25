from __future__ import annotations

import json
import os
import urllib.error
import urllib.request
import uuid
from dataclasses import dataclass
from typing import Any, Protocol

from .config import WorkspaceConfig
from .errors import ProviderUnavailable
from .identity import IdentityChain


class WorkspaceProvider(Protocol):
    def probe(self) -> dict[str, Any]: ...
    def create(self, identity: IdentityChain, profile: str, parameters: dict[str, Any]) -> dict[str, Any]: ...
    def stop(self, workspace_id: str) -> dict[str, Any]: ...
    def delete(self, workspace_id: str) -> dict[str, Any]: ...


class JsonHttpClient:
    def __init__(self, base_url: str, token_env: str, timeout: int):
        self.base_url, self.token_env, self.timeout = base_url, token_env, timeout

    def request(self, method: str, path: str, body: dict[str, Any] | None = None) -> Any:
        token = os.environ.get(self.token_env, "")
        if not token:
            raise ProviderUnavailable(f"missing credential environment variable {self.token_env}")
        data = None if body is None else json.dumps(body).encode()
        req = urllib.request.Request(self.base_url + path, data=data, method=method,
            headers={"Content-Type": "application/json", "Coder-Session-Token": token,
                     "Authorization": "Bearer " + token})
        try:
            with urllib.request.urlopen(req, timeout=self.timeout) as response:
                raw = response.read()
                return json.loads(raw) if raw else {}
        except (urllib.error.URLError, TimeoutError, json.JSONDecodeError) as exc:
            raise ProviderUnavailable(f"provider request failed: {method} {path}: {exc}") from exc


class CoderProvider:
    """Thin adapter over Coder's public HTTP API; no Core imports."""

    def __init__(self, config: WorkspaceConfig):
        self.config = config
        self.http = JsonHttpClient(config.coder_url, config.coder_token_env,
                                   config.coder_request_timeout_seconds)

    def probe(self) -> dict[str, Any]:
        result = self.http.request("GET", "/api/v2/buildinfo")
        return {"provider": "coder", "status": "READY", "build": result}

    def create(self, identity: IdentityChain, profile: str, parameters: dict[str, Any]) -> dict[str, Any]:
        identity.validate()
        name = f"{identity.tenant_id}-{identity.user_id}-{identity.agent_id}".lower()
        payload = {"name": name[:64], "template_id": self.config.coder_template_id,
                   "rich_parameter_values": [{"name": k, "value": str(v)}
                                             for k, v in sorted(parameters.items())]}
        result = self.http.request("POST", f"/api/v2/users/{identity.user_id}/workspaces", payload)
        return {"provider": "coder", "workspace_id": result.get("id"), "raw": result,
                "profile": profile}

    def stop(self, workspace_id: str) -> dict[str, Any]:
        result = self.http.request("POST", f"/api/v2/workspaces/{workspace_id}/builds",
                                   {"transition": "stop"})
        return {"provider": "coder", "workspace_id": workspace_id, "state": "STOPPING", "raw": result}

    def delete(self, workspace_id: str) -> dict[str, Any]:
        result = self.http.request("POST", f"/api/v2/workspaces/{workspace_id}/builds",
                                   {"transition": "delete", "orphan": False})
        return {"provider": "coder", "workspace_id": workspace_id, "state": "DELETING", "raw": result}


class SimulationProvider:
    def __init__(self): self.items: dict[str, str] = {}
    def probe(self): return {"provider": "simulation", "status": "READY"}
    def create(self, identity, profile, parameters):
        workspace_id = "ws-" + uuid.uuid4().hex[:16]; self.items[workspace_id] = "RUNNING"
        return {"provider": "simulation", "workspace_id": workspace_id,
                "state": "RUNNING", "profile": profile, "parameters": parameters}
    def stop(self, workspace_id):
        if workspace_id not in self.items: raise ProviderUnavailable("unknown workspace")
        self.items[workspace_id] = "STOPPED"
        return {"provider": "simulation", "workspace_id": workspace_id, "state": "STOPPED"}
    def delete(self, workspace_id):
        if workspace_id not in self.items: raise ProviderUnavailable("unknown workspace")
        del self.items[workspace_id]
        return {"provider": "simulation", "workspace_id": workspace_id, "state": "DELETED"}


class RuntimeGateway:
    """Module boundary: the workspace layer never imports Core internals."""

    def __init__(self, config: WorkspaceConfig):
        self.config = config
        self.http = None if config.execution_mode == "simulation" else JsonHttpClient(
            config.runtime_gateway_url, config.runtime_token_env,
            config.coder_request_timeout_seconds)

    def probe(self) -> dict[str, Any]:
        if self.http is None:
            return {"provider": "runtime-simulation", "status": "READY",
                    "contract": "rapids.agent-runtime-gateway/1.0"}
        result = self.http.request("GET", "/v1/health/ready")
        if result.get("status") != "READY":
            raise ProviderUnavailable("runtime gateway is not READY")
        return result

    def bind(self, identity: IdentityChain, workspace_id: str, profile: str) -> dict[str, Any]:
        identity.validate()
        body = {"tenant_id": identity.tenant_id, "user_id": identity.user_id,
                "agent_id": identity.agent_id, "memory_id": identity.memory_id,
                "workspace_id": workspace_id, "profile": profile}
        if self.http is None:
            return {"status": "BOUND", "binding_id": "bind-" + uuid.uuid4().hex[:16], **body}
        result = self.http.request("POST", "/v1/workspace-bindings", body)
        if result.get("status") != "BOUND": raise ProviderUnavailable("runtime binding not confirmed")
        return result

    def revoke(self, binding_id: str) -> dict[str, Any]:
        if self.http is None: return {"status": "REVOKED", "binding_id": binding_id}
        return self.http.request("POST", f"/v1/workspace-bindings/{binding_id}/revoke", {})

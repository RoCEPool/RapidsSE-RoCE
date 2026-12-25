from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from .errors import ConfigurationError


@dataclass(frozen=True)
class Quota:
    cpu: str
    memory: str
    ephemeral_storage: str
    gpu: int
    max_agents: int


@dataclass(frozen=True)
class WorkspaceConfig:
    source: Path
    enabled: bool
    execution_mode: str
    provider: str
    coder_url: str
    coder_token_env: str
    coder_template_id: str
    coder_request_timeout_seconds: int
    kubernetes_namespace_prefix: str
    kubernetes_service_account: str
    runtime_gateway_url: str
    runtime_token_env: str
    runtime_required: bool
    idle_ttl_minutes: int
    workspace_ttl_hours: int
    quota: Quota
    allowed_profiles: tuple[str, ...]
    default_profile: str
    evidence_root: Path


def _positive(mapping: dict[str, Any], name: str, default: int) -> int:
    value = int(mapping.get(name, default))
    if value <= 0:
        raise ConfigurationError(f"{name} must be positive")
    return value


def load_workspace_config(path: str | Path) -> WorkspaceConfig:
    source = Path(path).resolve()
    payload = json.loads(source.read_text(encoding="utf-8"))
    if payload.get("schema_version") != "rapids.workspace-integration/1.0":
        raise ConfigurationError("schema_version must be rapids.workspace-integration/1.0")
    mode = str(payload.get("execution", {}).get("mode", ""))
    if mode not in {"real", "simulation"}:
        raise ConfigurationError("execution.mode must be real or simulation")
    provider = str(payload.get("workspace", {}).get("provider", ""))
    expected = "coder_kubernetes" if mode == "real" else "simulation"
    if provider != expected:
        raise ConfigurationError(f"{mode} mode requires workspace.provider={expected}")
    coder = payload.get("coder", {})
    runtime = payload.get("runtime_gateway", {})
    kubernetes = payload.get("kubernetes", {})
    lifecycle = payload.get("lifecycle", {})
    profiles = tuple(str(x) for x in payload.get("profiles", {}).get("allowed", []))
    default_profile = str(payload.get("profiles", {}).get("default", ""))
    if not profiles or default_profile not in profiles:
        raise ConfigurationError("profiles.default must occur in non-empty profiles.allowed")
    if bool(runtime.get("required", True)) is not True:
        raise ConfigurationError("runtime_gateway.required must remain true (fail closed)")
    quota_data = payload.get("quota", {})
    quota = Quota(
        cpu=str(quota_data.get("cpu", "4")),
        memory=str(quota_data.get("memory", "16Gi")),
        ephemeral_storage=str(quota_data.get("ephemeral_storage", "20Gi")),
        gpu=int(quota_data.get("gpu", 0)),
        max_agents=_positive(quota_data, "max_agents", 4),
    )
    if quota.gpu < 0:
        raise ConfigurationError("quota.gpu cannot be negative")
    if mode == "real":
        required = {
            "coder.base_url": coder.get("base_url"),
            "coder.template_id": coder.get("template_id"),
            "runtime_gateway.base_url": runtime.get("base_url"),
        }
        missing = [k for k, v in required.items() if not str(v or "").strip()]
        if missing:
            raise ConfigurationError("missing real integration fields: " + ", ".join(missing))
    root = Path(str(payload.get("evidence", {}).get("root", "runtime/workspace-evidence")))
    if not root.is_absolute():
        root = (source.parent / root).resolve()
    return WorkspaceConfig(
        source=source, enabled=bool(payload.get("enabled", True)), execution_mode=mode,
        provider=provider, coder_url=str(coder.get("base_url", "simulation://coder")).rstrip("/"),
        coder_token_env=str(coder.get("token_env", "CODER_SESSION_TOKEN")),
        coder_template_id=str(coder.get("template_id", "simulation-template")),
        coder_request_timeout_seconds=_positive(coder, "request_timeout_seconds", 15),
        kubernetes_namespace_prefix=str(kubernetes.get("namespace_prefix", "ramf-ws")),
        kubernetes_service_account=str(kubernetes.get("service_account", "ramf-workspace")),
        runtime_gateway_url=str(runtime.get("base_url", "simulation://runtime")).rstrip("/"),
        runtime_token_env=str(runtime.get("token_env", "RAMF_RUNTIME_TOKEN")),
        runtime_required=True,
        idle_ttl_minutes=_positive(lifecycle, "idle_ttl_minutes", 60),
        workspace_ttl_hours=_positive(lifecycle, "workspace_ttl_hours", 24),
        quota=quota, allowed_profiles=profiles, default_profile=default_profile,
        evidence_root=root,
    )

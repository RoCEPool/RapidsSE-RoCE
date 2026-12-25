from __future__ import annotations

import hashlib
import json
from typing import Any

from .config import WorkspaceConfig
from .identity import IdentityChain


def _dns(value: str) -> str:
    cleaned = "".join(ch.lower() if ch.isalnum() else "-" for ch in value).strip("-")
    digest = hashlib.sha256(value.encode()).hexdigest()[:8]
    return (cleaned[:45] + "-" + digest) if len(cleaned) > 45 else cleaned


def render_policy_bundle(config: WorkspaceConfig, identity: IdentityChain) -> list[dict[str, Any]]:
    """Render namespaced policy; application is delegated to GitOps/admin tooling."""
    identity.validate(); labels = identity.labels()
    namespace = _dns(f"{config.kubernetes_namespace_prefix}-{identity.tenant_id}-{identity.user_id}")
    rq_hard = {"requests.cpu": config.quota.cpu, "limits.cpu": config.quota.cpu,
               "requests.memory": config.quota.memory, "limits.memory": config.quota.memory,
               "requests.ephemeral-storage": config.quota.ephemeral_storage,
               "limits.ephemeral-storage": config.quota.ephemeral_storage,
               "count/pods": str(max(4, config.quota.max_agents * 2))}
    if config.quota.gpu:
        rq_hard["requests.nvidia.com/gpu"] = str(config.quota.gpu)
    return [
        {"apiVersion": "v1", "kind": "Namespace", "metadata": {"name": namespace, "labels": labels}},
        {"apiVersion": "v1", "kind": "ResourceQuota", "metadata": {"name": "workspace-quota", "namespace": namespace},
         "spec": {"hard": rq_hard}},
        {"apiVersion": "networking.k8s.io/v1", "kind": "NetworkPolicy",
         "metadata": {"name": "default-deny", "namespace": namespace},
         "spec": {"podSelector": {}, "policyTypes": ["Ingress", "Egress"]}},
        {"apiVersion": "v1", "kind": "ServiceAccount",
         "metadata": {"name": config.kubernetes_service_account, "namespace": namespace,
                      "labels": labels}, "automountServiceAccountToken": False},
    ]


def canonical_bundle(config: WorkspaceConfig, identity: IdentityChain) -> str:
    return json.dumps(render_policy_bundle(config, identity), ensure_ascii=False,
                      sort_keys=True, indent=2) + "\n"

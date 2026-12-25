from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from .errors import ConfigurationError


@dataclass(frozen=True)
class JdbcConfig:
    url: str
    driver_jar: Path
    driver_class: str
    user_env: str
    password_env: str
    java_command: str
    bridge_classpath: Path


@dataclass(frozen=True)
class AgentMemoryConfig:
    source: Path
    execution_mode: str
    metadata_provider: str
    sqlite_path: Path | None
    jdbc: JdbcConfig | None
    schema_path: Path
    auto_initialize_schema: bool
    object_store_provider: str
    ragssd_config: Path
    vector_dimensions: int
    top_k: int
    default_token_budget: int
    max_token_budget: int
    max_prompt_bytes: int
    max_prefix_kv_bytes: int
    evidence_root: Path
    instance_quota_bytes: int
    max_memories_per_scan: int
    delivery_provider: str
    delivery_command: tuple[str, ...]
    delivery_max_retries: int
    delivery_retry_backoff_ms: int
    delivery_queue_capacity: int
    delivery_high_watermark: int
    rmdp_enabled: bool
    rmdp_key_env: str
    rmdp_provider_key_env: str
    rmdp_ticket_ttl_seconds: int
    rmdp_policy_version: str


def _absolute(value: Any, label: str, base: Path) -> Path:
    path = Path(str(value)).expanduser()
    if not path.is_absolute():
        path = (base / path).resolve()
    return path


def _positive(mapping: dict[str, Any], key: str, default: int) -> int:
    value = int(mapping.get(key, default))
    if value <= 0:
        raise ConfigurationError(f"{key} must be positive")
    return value


def load_config(path: str | Path) -> AgentMemoryConfig:
    source = Path(path).resolve()
    payload = json.loads(source.read_text(encoding="utf-8"))
    if payload.get("schema_version") != "rapids.agent-memory-config/1.0":
        raise ConfigurationError("schema_version must be rapids.agent-memory-config/1.0")
    mode = str(payload.get("execution", {}).get("mode", ""))
    if mode not in {"real", "simulation"}:
        raise ConfigurationError("execution.mode must be real or simulation")
    metadata = payload.get("metadata", {})
    provider = str(metadata.get("provider", ""))
    if mode == "real" and provider != "jdbc":
        raise ConfigurationError("real mode requires metadata.provider=jdbc")
    if mode == "simulation" and provider != "sqlite_simulation":
        raise ConfigurationError("simulation mode requires metadata.provider=sqlite_simulation")
    base = source.parent
    sqlite_path: Path | None = None
    jdbc: JdbcConfig | None = None
    if provider == "sqlite_simulation":
        sqlite_path = _absolute(metadata.get("sqlite_path", "runtime/metadata.sqlite3"),
                                "metadata.sqlite_path", base)
    else:
        item = metadata.get("jdbc", {})
        required = ["url", "driver_jar", "driver_class", "bridge_classpath"]
        missing = [key for key in required if not str(item.get(key, "")).strip()]
        if missing:
            raise ConfigurationError(f"metadata.jdbc missing: {', '.join(missing)}")
        jdbc = JdbcConfig(
            url=str(item["url"]), driver_jar=_absolute(item["driver_jar"], "driver_jar", base),
            driver_class=str(item["driver_class"]),
            user_env=str(item.get("user_env", "RAPIDS_JDBC_USER")),
            password_env=str(item.get("password_env", "RAPIDS_JDBC_PASSWORD")),
            java_command=str(item.get("java_command", "java")),
            bridge_classpath=_absolute(item["bridge_classpath"], "bridge_classpath", base),
        )
    vectors = payload.get("vectors", {})
    context = payload.get("context_pack", {})
    security = payload.get("security", {})
    rmdp = security.get("rmdp", {})
    if not isinstance(rmdp, dict):
        raise ConfigurationError("security.rmdp must be an object")
    rmdp_enabled = bool(rmdp.get("enabled", True))
    if not rmdp_enabled:
        raise ConfigurationError("security.rmdp.enabled must remain true for safe E2E operation")
    rmdp_key_env = str(rmdp.get("key_env", "RMDP_HMAC_KEY")).strip()
    if not rmdp_key_env:
        raise ConfigurationError("security.rmdp.key_env must be non-empty")
    rmdp_provider_key_env = str(rmdp.get("provider_key_env", "RMDP_PROVIDER_HMAC_KEY")).strip()
    if not rmdp_provider_key_env:
        raise ConfigurationError("security.rmdp.provider_key_env must be non-empty")
    rmdp_policy_version = str(rmdp.get("policy_version", "rmdp-policy-v1")).strip()
    if not rmdp_policy_version:
        raise ConfigurationError("security.rmdp.policy_version must be non-empty")
    dimensions = _positive(vectors, "dimensions", 1536)
    if dimensions != 1536:
        raise ConfigurationError("Phase 1+2 freezes vectors.dimensions at 1536")
    top_k = _positive(context, "top_k", 32)
    if top_k != 32:
        raise ConfigurationError("Phase 1+2 freezes context_pack.top_k at 32")
    default_token_budget = _positive(context, "default_token_budget", 8192)
    max_token_budget = _positive(context, "max_token_budget", 1 << 20)
    if default_token_budget > max_token_budget:
        raise ConfigurationError("context_pack.default_token_budget cannot exceed max_token_budget")
    max_prompt_bytes = _positive(context, "max_prompt_bytes", 1 << 20)
    quota = _positive(security, "instance_quota_bytes", 1 << 30)
    delivery = payload.get("delivery", {})
    delivery_provider = str(delivery.get("provider", ""))
    if mode == "simulation" and delivery_provider != "simulation":
        raise ConfigurationError("simulation mode requires delivery.provider=simulation")
    if mode == "real" and delivery_provider != "external_gpu_evidence":
        raise ConfigurationError("real mode requires delivery.provider=external_gpu_evidence")
    delivery_command = delivery.get("external_command", [])
    if not isinstance(delivery_command, list) or not all(isinstance(item, str) for item in delivery_command):
        raise ConfigurationError("delivery.external_command must be a string array")
    if mode == "real" and not delivery_command:
        raise ConfigurationError("real mode requires delivery.external_command")
    queue_capacity = _positive(delivery, "queue_capacity", 4096)
    high_watermark = _positive(delivery, "high_watermark", max(1, queue_capacity * 3 // 4))
    if high_watermark > queue_capacity:
        raise ConfigurationError("delivery.high_watermark cannot exceed queue_capacity")
    kv = payload.get("kv", {})
    max_prefix_kv_bytes = _positive(kv, "max_entry_bytes", 64 << 20)
    object_store = payload.get("object_store", {})
    object_store_provider = str(object_store.get("provider", "")).strip()
    if object_store_provider == "sefs":
        raise ConfigurationError("object_store.provider=sefs is reserved for a future certified provider")
    expected_object_store = "ragssd" if mode == "real" else "ragssd_simulation"
    if object_store_provider != expected_object_store:
        raise ConfigurationError(
            f"{mode} mode requires object_store.provider={expected_object_store}")
    return AgentMemoryConfig(
        source=source, execution_mode=mode, metadata_provider=provider,
        sqlite_path=sqlite_path, jdbc=jdbc,
        schema_path=_absolute(metadata.get("schema_path", "../sql/001_agent_memory_schema.sql"),
                              "metadata.schema_path", base),
        auto_initialize_schema=bool(metadata.get("auto_initialize_schema", True)),
        object_store_provider=object_store_provider,
        ragssd_config=_absolute(object_store.get("ragssd_config", ""),
                                "object_store.ragssd_config", base),
        vector_dimensions=dimensions, top_k=top_k,
        default_token_budget=default_token_budget,
        max_token_budget=max_token_budget,
        max_prompt_bytes=max_prompt_bytes,
        max_prefix_kv_bytes=max_prefix_kv_bytes,
        evidence_root=_absolute(payload.get("evidence", {}).get("root", "runtime/evidence"),
                                "evidence.root", base),
        instance_quota_bytes=quota,
        max_memories_per_scan=_positive(vectors, "max_memories_per_scan", 10000),
        delivery_provider=delivery_provider,
        delivery_command=tuple(delivery_command),
        delivery_max_retries=_positive(delivery, "max_retries", 3),
        delivery_retry_backoff_ms=_positive(delivery, "retry_backoff_ms", 25),
        delivery_queue_capacity=queue_capacity,
        delivery_high_watermark=high_watermark,
        rmdp_enabled=rmdp_enabled,
        rmdp_key_env=rmdp_key_env,
        rmdp_provider_key_env=rmdp_provider_key_env,
        rmdp_ticket_ttl_seconds=_positive(rmdp, "ticket_ttl_seconds", 3600),
        rmdp_policy_version=rmdp_policy_version,
    )

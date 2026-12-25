from __future__ import annotations

import json
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def make_config(root: Path, *, quota: int = 1 << 30) -> Path:
    ragssd = root / "ragssd.json"
    ragssd.write_text(json.dumps({
        "schema_version": "ragssd.config/1.0", "execution": {"mode": "simulation"},
        "metadata": {"root": str(root / "object-metadata"), "shards": 16,
                     "connection_cache": 32, "sqlite_sync": "FULL"},
        "array": {"volumes": [{"id": f"ssd{i}", "path": str(root / f"ssd{i}"), "enabled": True,
                                  "weight": 100} for i in range(2)],
                  "replicas": 2, "pack_size_bytes": 64 << 20, "alignment_bytes": 4096,
                  "stripe_threshold_bytes": 8 << 20, "stripe_size_bytes": 1 << 20,
                  "fsync_data": True},
        "prefetch": {"io_workers": 4},
        "gpu": {"provider": "simulation", "external_command": [], "require_consume_ack": True},
        "evidence": {"root": str(root / "ragssd-evidence")},
    }, indent=2) + "\n", encoding="utf-8")
    config = root / "agent.json"
    config.write_text(json.dumps({
        "schema_version": "rapids.agent-memory-config/1.0", "execution": {"mode": "simulation"},
        "metadata": {"provider": "sqlite_simulation", "sqlite_path": str(root / "metadata.sqlite3"),
                     "schema_path": str(ROOT / "sql/001_agent_memory_schema.sql"),
                     "auto_initialize_schema": True},
        "object_store": {"provider": "ragssd_simulation", "ragssd_config": str(ragssd)},
        "vectors": {"dimensions": 1536, "max_memories_per_scan": 10000},
        "context_pack": {"top_k": 32, "default_token_budget": 8192,
                         "max_token_budget": 1048576, "max_prompt_bytes": 1048576},
        "kv": {"max_entry_bytes": 67108864},
        "delivery": {"provider": "simulation", "external_command": [], "max_retries": 3,
                     "retry_backoff_ms": 1, "queue_capacity": 4096, "high_watermark": 3072},
        "security": {"instance_quota_bytes": quota,
                     "rmdp": {"enabled": True, "key_env": "RMDP_HMAC_KEY",
                              "provider_key_env": "RMDP_PROVIDER_HMAC_KEY",
                              "ticket_ttl_seconds": 3600, "policy_version": "rmdp-policy-v1"}},
        "evidence": {"root": str(root / "evidence")},
    }, indent=2) + "\n", encoding="utf-8")
    return config


def unit_vector(index: int = 0) -> list[float]:
    values = [0.0] * 1536
    values[index] = 1.0
    return values

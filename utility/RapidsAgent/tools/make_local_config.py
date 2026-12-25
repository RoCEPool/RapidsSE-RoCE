#!/usr/bin/env python3
from __future__ import annotations

import argparse
import json
from pathlib import Path


def write(path: Path, payload: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate a simulation-only local Agent Memory Config")
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--volumes", type=int, default=2)
    args = parser.parse_args()
    root = args.root.resolve(); output = args.output.resolve()
    ragssd = output.parent / "ragssd.simulation.generated.json"
    write(ragssd, {
        "schema_version": "ragssd.config/1.0", "execution": {"mode": "simulation"},
        "metadata": {"root": str(root / "ragssd-metadata"), "shards": 16,
                     "connection_cache": 32, "sqlite_sync": "FULL"},
        "array": {"volumes": [{"id": f"ssd{i}", "path": str(root / f"ssd{i}"), "enabled": True,
                                  "weight": 100} for i in range(args.volumes)],
                  "replicas": min(2, args.volumes), "pack_size_bytes": 64 << 20,
                  "alignment_bytes": 4096, "stripe_threshold_bytes": 8 << 20,
                  "stripe_size_bytes": 1 << 20, "fsync_data": True},
        "prefetch": {"io_workers": 8},
        "gpu": {"provider": "simulation", "external_command": [], "require_consume_ack": True},
        "evidence": {"root": str(root / "ragssd-evidence")},
    })
    write(output, {
        "schema_version": "rapids.agent-memory-config/1.0", "execution": {"mode": "simulation"},
        "metadata": {"provider": "sqlite_simulation", "sqlite_path": str(root / "metadata-simulation.sqlite3"),
                     "schema_path": str(Path(__file__).resolve().parents[1] / "sql/001_agent_memory_schema.sql"),
                     "auto_initialize_schema": True},
        "object_store": {"provider": "ragssd_simulation", "ragssd_config": str(ragssd)},
        "vectors": {"dimensions": 1536, "max_memories_per_scan": 10000},
        "context_pack": {"top_k": 32, "default_token_budget": 8192,
                         "max_token_budget": 1048576, "max_prompt_bytes": 1048576},
        "kv": {"max_entry_bytes": 67108864},
        "delivery": {"provider": "simulation", "external_command": [], "max_retries": 3,
                     "retry_backoff_ms": 25, "queue_capacity": 4096, "high_watermark": 3072},
        "security": {"instance_quota_bytes": 1 << 30,
                     "rmdp": {"enabled": True, "key_env": "RMDP_HMAC_KEY",
                              "provider_key_env": "RMDP_PROVIDER_HMAC_KEY",
                              "ticket_ttl_seconds": 3600, "policy_version": "rmdp-policy-v1"}},
        "evidence": {"root": str(root / "agent-memory-evidence")},
    })
    print(output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

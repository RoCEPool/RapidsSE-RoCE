from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from .errors import ConfigError
from .util import ensure_absolute_directory


@dataclass(frozen=True)
class VolumeConfig:
    volume_id: str
    path: Path
    enabled: bool = True
    weight: int = 100


@dataclass(frozen=True)
class RuntimeConfig:
    source: Path
    execution_mode: str
    metadata_root: Path
    metadata_shards: int
    sqlite_sync: str
    connection_cache: int
    volumes: tuple[VolumeConfig, ...]
    replicas: int
    pack_size_bytes: int
    alignment_bytes: int
    stripe_threshold_bytes: int
    stripe_size_bytes: int
    io_workers: int
    fsync_data: bool
    evidence_root: Path
    gpu_provider: str
    gpu_command: tuple[str, ...]
    require_consume_ack: bool


def _positive_int(mapping: dict[str, Any], key: str, default: int) -> int:
    value = int(mapping.get(key, default))
    if value <= 0:
        raise ConfigError(f"{key} must be positive")
    return value


def load_config(path: str | Path) -> RuntimeConfig:
    source = Path(path).resolve()
    payload = json.loads(source.read_text(encoding="utf-8"))
    if payload.get("schema_version") != "ragssd.config/1.0":
        raise ConfigError("schema_version must be ragssd.config/1.0")
    execution = payload.get("execution", {})
    mode = str(execution.get("mode", "real"))
    if mode not in {"real", "simulation"}:
        raise ConfigError("execution.mode must be real or simulation")
    metadata = payload.get("metadata", {})
    array = payload.get("array", {})
    prefetch = payload.get("prefetch", {})
    evidence = payload.get("evidence", {})
    gpu = payload.get("gpu", {})
    metadata_root = ensure_absolute_directory(str(metadata.get("root", "")), "metadata.root")
    evidence_root = ensure_absolute_directory(str(evidence.get("root", "")), "evidence.root")
    volumes: list[VolumeConfig] = []
    seen: set[str] = set()
    for item in array.get("volumes", []):
        volume_id = str(item.get("id", "")).strip()
        if not volume_id or volume_id in seen:
            raise ConfigError(f"invalid or duplicate volume id: {volume_id!r}")
        seen.add(volume_id)
        volumes.append(VolumeConfig(volume_id, ensure_absolute_directory(str(item.get("path", "")),
                                                                       f"volume {volume_id}"),
                                    bool(item.get("enabled", True)), int(item.get("weight", 100))))
    enabled = [item for item in volumes if item.enabled]
    if not enabled:
        raise ConfigError("at least one enabled SSD volume is required")
    replicas = _positive_int(array, "replicas", 1)
    if replicas > len(enabled):
        raise ConfigError("array.replicas exceeds enabled volume count")
    shards = _positive_int(metadata, "shards", 256)
    if shards & (shards - 1):
        raise ConfigError("metadata.shards must be a power of two")
    alignment = _positive_int(array, "alignment_bytes", 4096)
    if alignment & (alignment - 1):
        raise ConfigError("array.alignment_bytes must be a power of two")
    provider = str(gpu.get("provider", "disabled"))
    if mode == "real" and provider == "simulation":
        raise ConfigError("simulation GPU provider is forbidden in real execution mode")
    command = gpu.get("external_command", [])
    if not isinstance(command, list) or not all(isinstance(item, str) for item in command):
        raise ConfigError("gpu.external_command must be a string array")
    return RuntimeConfig(
        source=source,
        execution_mode=mode,
        metadata_root=metadata_root,
        metadata_shards=shards,
        sqlite_sync=str(metadata.get("sqlite_sync", "NORMAL")).upper(),
        connection_cache=_positive_int(metadata, "connection_cache", 32),
        volumes=tuple(volumes),
        replicas=replicas,
        pack_size_bytes=_positive_int(array, "pack_size_bytes", 1 << 30),
        alignment_bytes=alignment,
        stripe_threshold_bytes=_positive_int(array, "stripe_threshold_bytes", 8 << 20),
        stripe_size_bytes=_positive_int(array, "stripe_size_bytes", 1 << 20),
        io_workers=_positive_int(prefetch, "io_workers", 16),
        fsync_data=bool(array.get("fsync_data", True)),
        evidence_root=evidence_root,
        gpu_provider=provider,
        gpu_command=tuple(command),
        require_consume_ack=bool(gpu.get("require_consume_ack", True)),
    )

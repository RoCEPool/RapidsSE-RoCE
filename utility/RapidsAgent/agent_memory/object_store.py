from __future__ import annotations

import hashlib
import json
import math
import struct
import threading
from pathlib import Path
from typing import Iterable

from ragssd.config import load_config as load_ragssd_config
from ragssd.errors import NotFound as RagssdNotFound
from ragssd.filesystem import ObjectFileSystem

from .config import AgentMemoryConfig
from .errors import ConfigurationError, NotFound
from .metadata import ScopeKey


_PROVIDER_LOCKS_GUARD = threading.RLock()
_PROVIDER_LOCKS: dict[str, threading.RLock] = {}


def _provider_lock(config_path: Path) -> threading.RLock:
    key = str(config_path.resolve())
    with _PROVIDER_LOCKS_GUARD:
        return _PROVIDER_LOCKS.setdefault(key, threading.RLock())


def _component(value: str) -> str:
    return hashlib.sha256(value.encode("utf-8")).hexdigest()[:24]


def encode_vector(values: Iterable[float], dimensions: int) -> bytes:
    vector = [float(value) for value in values]
    if len(vector) != dimensions:
        raise ValueError(f"vector must contain exactly {dimensions} values")
    if not all(math.isfinite(value) for value in vector):
        raise ValueError("vector contains a non-finite value")
    return struct.pack("<8sI", b"AMVEC001", dimensions) + struct.pack(f"<{dimensions}f", *vector)


def decode_vector(payload: bytes, dimensions: int) -> list[float]:
    header_size = struct.calcsize("<8sI")
    if len(payload) != header_size + dimensions * 4:
        raise ValueError("vector object size mismatch")
    magic, stored_dimensions = struct.unpack("<8sI", payload[:header_size])
    if magic != b"AMVEC001" or stored_dimensions != dimensions:
        raise ValueError("vector object header mismatch")
    return list(struct.unpack(f"<{dimensions}f", payload[header_size:]))


def cosine(left: list[float], right: list[float]) -> float:
    dot = sum(a * b for a, b in zip(left, right))
    left_norm = math.sqrt(sum(value * value for value in left))
    right_norm = math.sqrt(sum(value * value for value in right))
    if left_norm == 0 or right_norm == 0:
        return 0.0
    return dot / (left_norm * right_norm)


class RagssdAgentObjectStore:
    def __init__(self, config: AgentMemoryConfig):
        ragssd_config = load_ragssd_config(config.ragssd_config)
        if ragssd_config.execution_mode != config.execution_mode:
            raise ConfigurationError("Agent Memory and RAGSSD execution modes must match")
        expected = "ragssd" if config.execution_mode == "real" else "ragssd_simulation"
        if config.object_store_provider != expected:
            raise ConfigurationError(f"object store contract requires {expected}")
        self.provider_id = config.object_store_provider
        self.execution_mode = config.execution_mode
        # Liveness probes and namespace/data publication share the same lock.
        # This deliberately favors correctness over simulated write throughput
        # and also covers multiple service instances using one RAGSSD config.
        self._operation_lock = _provider_lock(config.ragssd_config)
        self.filesystem = ObjectFileSystem(ragssd_config)

    def assert_available(self) -> dict[str, object]:
        with self._operation_lock:
            health = self.filesystem.health()
            array = health.get("array", {})
            if health.get("execution_mode") != self.execution_mode or array.get("status") != "READY":
                raise ConfigurationError("RAGSSD provider liveness probe failed")
            self.filesystem.stat("/")
        return {"provider": self.provider_id, "status": "READY",
                "online_volumes": array.get("online_volumes"),
                "required_replicas": array.get("required_replicas")}

    @staticmethod
    def scope_root(scope: ScopeKey) -> str:
        return "/agent-memory/" + "/".join(_component(value) for value in scope.params())

    def paths_for_memory(self, scope: ScopeKey, memory_id: str) -> tuple[str, str]:
        root = self.scope_root(scope)
        return f"{root}/memories/{memory_id}.json", f"{root}/vectors/{memory_id}.vec"

    def path_for_context(self, scope: ScopeKey, context_id: str) -> str:
        return f"{self.scope_root(scope)}/contexts/{context_id}.json"

    def path_for_prompt(self, scope: ScopeKey, context_id: str) -> str:
        return f"{self.scope_root(scope)}/prompts/{context_id}.json"

    def path_for_kv(self, scope: ScopeKey, kv_id: str) -> str:
        return f"{self.scope_root(scope)}/prefix-kv/{kv_id}.bin"

    def write(self, path: str, payload: bytes) -> dict[str, object]:
        with self._operation_lock:
            parent = str(Path(path).parent)
            self.filesystem.mkdir(parent, parents=True)
            record = self.filesystem.write(path, payload)
            return self.filesystem.inode_stat(record)

    def read(self, path: str) -> bytes:
        try:
            with self._operation_lock:
                return self.filesystem.read(path)
        except RagssdNotFound as error:
            raise NotFound(f"RAGSSD object path not found: {path}") from error

    def stat(self, path: str) -> dict[str, object]:
        try:
            with self._operation_lock:
                return self.filesystem.stat(path)
        except RagssdNotFound as error:
            raise NotFound(f"RAGSSD object path not found: {path}") from error

    def remove(self, path: str) -> None:
        try:
            with self._operation_lock:
                self.filesystem.unlink(path)
        except RagssdNotFound:
            pass

    def write_json(self, path: str, payload: object) -> dict[str, object]:
        return self.write(path, json.dumps(payload, ensure_ascii=False, separators=(",", ":"),
                                           sort_keys=True).encode("utf-8"))

    def read_json(self, path: str) -> dict[str, object]:
        return json.loads(self.read(path))

    def close(self) -> None:
        self.filesystem.close()

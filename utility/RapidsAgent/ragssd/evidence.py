from __future__ import annotations

import fcntl
import json
import os
from pathlib import Path
from typing import Any, Iterable

from .config import RuntimeConfig
from .util import now_ns


class EvidenceLog:
    def __init__(self, config: RuntimeConfig):
        self.config = config
        config.evidence_root.mkdir(parents=True, exist_ok=True)
        self.path = config.evidence_root / f"events.{config.execution_mode}.jsonl"

    def append(self, event_type: str, **fields: Any) -> dict[str, Any]:
        payload = {"schema_version": "ragssd.event/1.0", "event_type": event_type,
                   "execution_mode": self.config.execution_mode, "timestamp_ns": now_ns(), **fields}
        line = json.dumps(payload, ensure_ascii=False, separators=(",", ":")) + "\n"
        descriptor = os.open(self.path, os.O_CREAT | os.O_WRONLY | os.O_APPEND, 0o640)
        try:
            fcntl.flock(descriptor, fcntl.LOCK_EX)
            os.write(descriptor, line.encode("utf-8"))
            os.fsync(descriptor)
            fcntl.flock(descriptor, fcntl.LOCK_UN)
        finally:
            os.close(descriptor)
        return payload

    def read(self, context_id: str | None = None, trace_id: str | None = None) -> list[dict[str, Any]]:
        if not self.path.exists():
            return []
        result = []
        for line in self.path.read_text(encoding="utf-8").splitlines():
            if not line.strip():
                continue
            item = json.loads(line)
            if context_id is not None and item.get("context_id") != context_id:
                continue
            if trace_id is not None and item.get("trace_id") != trace_id:
                continue
            result.append(item)
        return result


class ClosureValidator:
    REQUIRED_ORDER = ("OBJECT_LOOKUP", "SSD_READ_COMPLETE", "HBM_COMMIT", "GPU_CONSUME")

    @classmethod
    def validate(cls, events: Iterable[dict[str, Any]], execution_mode: str,
                 context_id: str, trace_id: str, object_ids: Iterable[str]) -> dict[str, Any]:
        source = [item for item in events if item.get("context_id") == context_id and
                  item.get("trace_id") == trace_id]
        errors: list[str] = []
        object_results: dict[str, Any] = {}
        for object_id in object_ids:
            selected = [item for item in source if item.get("object_id") == object_id]
            event_by_type: dict[str, dict[str, Any]] = {}
            for item in selected:
                event_by_type.setdefault(str(item.get("event_type")), item)
            missing = [name for name in cls.REQUIRED_ORDER if name not in event_by_type]
            local_errors = [f"missing:{name}" for name in missing]
            if not missing:
                ordered = [int(event_by_type[name]["timestamp_ns"]) for name in cls.REQUIRED_ORDER]
                if ordered != sorted(ordered):
                    local_errors.append("event_order_invalid")
                commit = event_by_type["HBM_COMMIT"]
                consume = event_by_type["GPU_CONSUME"]
                for key in ("gpu_uuid", "hbm_allocation_id"):
                    if not commit.get(key) or commit.get(key) != consume.get(key):
                        local_errors.append(f"identity_mismatch:{key}")
                deadline = int(commit.get("consumer_deadline_ns", 0))
                if deadline <= 0 or int(consume["timestamp_ns"]) > deadline:
                    local_errors.append("consumer_deadline_missed")
                if int(commit.get("bytes", -1)) != int(consume.get("bytes", -2)):
                    local_errors.append("byte_count_mismatch")
                if execution_mode == "real":
                    if commit.get("provider_attestation") != "REAL_CUFILE_OR_VENDOR_DMA":
                        local_errors.append("real_provider_attestation_missing")
                    evidence_path = consume.get("consumer_evidence_path")
                    if not evidence_path or not Path(str(evidence_path)).is_file():
                        local_errors.append("consumer_evidence_file_missing")
                    if int(consume.get("vllm_counter_end", 0)) <= int(consume.get("vllm_counter_start", 0)):
                        local_errors.append("vllm_counter_not_advanced")
            object_results[object_id] = {"status": "PASS" if not local_errors else "FAIL",
                                         "errors": local_errors}
            errors.extend(f"{object_id}:{item}" for item in local_errors)
        if execution_mode == "simulation":
            status = "SIMULATION_ONLY_PASS" if not errors else "SIMULATION_FAIL"
            ready_for_real = False
        else:
            status = "REAL_PASS" if not errors else "REAL_FAIL"
            ready_for_real = not errors
        return {"schema_version": "ragssd.data-consumption-closure/1.0", "status": status,
                "execution_mode": execution_mode, "context_id": context_id, "trace_id": trace_id,
                "objects": object_results, "errors": errors,
                "ready_for_real_acceptance": ready_for_real,
                "simulation_only": execution_mode == "simulation"}

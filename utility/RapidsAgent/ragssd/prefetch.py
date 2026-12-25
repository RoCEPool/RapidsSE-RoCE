from __future__ import annotations

import secrets
from pathlib import Path
from typing import Any, Iterable

from .config import RuntimeConfig
from .evidence import ClosureValidator, EvidenceLog
from .filesystem import ObjectFileSystem
from .gpu import CommitResult, build_gpu_provider
from .util import now_ns


class ContextPrefetchEngine:
    def __init__(self, config: RuntimeConfig, filesystem: ObjectFileSystem):
        self.config = config
        self.filesystem = filesystem
        self.evidence = EvidenceLog(config)
        self.provider = build_gpu_provider(config)

    def _resolve_object(self, value: str) -> dict[str, Any]:
        if value.startswith("/"):
            record = self.filesystem.metadata.resolve(value)
            if not record.object_id:
                raise ValueError(f"path is not a data object: {value}")
            object_id = record.object_id
        else:
            object_id = value
            record = self.filesystem.metadata.lookup_object(object_id)
        plan = self.filesystem.object_plan(object_id)
        plan["path_or_object"] = value
        return plan

    def prefetch(self, objects: Iterable[str], context_id: str, target_gpu: str,
                 deadline_ns: int, trace_id: str | None = None,
                 simulation_auto_consume: bool = True) -> dict[str, Any]:
        trace_id = trace_id or f"trace-{secrets.token_hex(12)}"
        object_values = list(objects)
        if not object_values:
            raise ValueError("at least one object is required")
        if deadline_ns <= now_ns():
            raise ValueError("consumer deadline is already in the past")
        commits: list[dict[str, Any]] = []
        for value in object_values:
            plan = self._resolve_object(value)
            object_id = str(plan["object_id"])
            self.evidence.append("OBJECT_LOOKUP", context_id=context_id, trace_id=trace_id,
                                 object_id=object_id, inode=plan["inode"], version=plan["version"],
                                 bytes=plan["size"], consumer_deadline_ns=deadline_ns,
                                 target_gpu=target_gpu)
            self.evidence.append("SSD_READ_START", context_id=context_id, trace_id=trace_id,
                                 object_id=object_id, bytes=plan["size"],
                                 physical_extents=plan["physical_extents"], consumer_deadline_ns=deadline_ns)

            def load(plan: dict[str, Any] = plan) -> bytes:
                return self.filesystem.read_object(str(plan["object_id"]))

            commit: CommitResult = self.provider.commit(plan, load, target_gpu, deadline_ns)
            read_complete_ns = max(1, commit.committed_at_ns - 1)
            self.evidence.append("SSD_READ_COMPLETE", timestamp_ns=read_complete_ns,
                                 context_id=context_id, trace_id=trace_id,
                                 object_id=object_id, bytes=commit.bytes, checksum=plan["checksum"],
                                 provider=commit.provider, consumer_deadline_ns=deadline_ns)
            self.evidence.append("HBM_COMMIT", timestamp_ns=commit.committed_at_ns,
                                 context_id=context_id, trace_id=trace_id, object_id=object_id,
                                 bytes=commit.bytes, gpu_uuid=commit.gpu_uuid,
                                 hbm_allocation_id=commit.hbm_allocation_id,
                                 provider=commit.provider, provider_attestation=commit.provider_attestation,
                                 raw_evidence_path=commit.raw_evidence_path,
                                 consumer_deadline_ns=deadline_ns)
            commit_payload = {"object_id": object_id, "bytes": commit.bytes, "gpu_uuid": commit.gpu_uuid,
                              "hbm_allocation_id": commit.hbm_allocation_id, "provider": commit.provider,
                              "provider_attestation": commit.provider_attestation}
            commits.append(commit_payload)
            if self.config.execution_mode == "simulation" and simulation_auto_consume:
                self.evidence.append("GPU_CONSUME", context_id=context_id, trace_id=trace_id,
                                     object_id=object_id, bytes=commit.bytes, gpu_uuid=commit.gpu_uuid,
                                     hbm_allocation_id=commit.hbm_allocation_id,
                                     consumer_deadline_ns=deadline_ns, simulated=True,
                                     consumer_evidence_path=commit.raw_evidence_path,
                                     vllm_counter_start=0, vllm_counter_end=1)
        return {"schema_version": "ragssd.prefetch-result/1.0", "execution_mode": self.config.execution_mode,
                "context_id": context_id, "trace_id": trace_id, "consumer_deadline_ns": deadline_ns,
                "target_gpu": target_gpu, "commits": commits,
                "acceptance_claim": "SIMULATION_ONLY" if self.config.execution_mode == "simulation"
                else "PENDING_REAL_GPU_CONSUME_ACK"}

    def consume_ack(self, context_id: str, trace_id: str, object_id: str, gpu_uuid: str,
                    hbm_allocation_id: str, byte_count: int, consumer_evidence_path: str,
                    consumer_pid: int, vllm_counter_start: int, vllm_counter_end: int) -> dict[str, Any]:
        if self.config.execution_mode != "real":
            raise ValueError("manual consume acknowledgements are real-mode only")
        evidence_path = Path(consumer_evidence_path)
        if not evidence_path.is_file():
            raise ValueError("consumer evidence file does not exist")
        if consumer_pid <= 0:
            raise ValueError("consumer PID must be positive")
        if not Path(f"/proc/{consumer_pid}").is_dir():
            raise ValueError("consumer PID is not alive at acknowledgement time")
        try:
            raw = __import__("json").loads(evidence_path.read_text(encoding="utf-8"))
        except Exception as error:
            raise ValueError(f"consumer evidence is not valid JSON: {error}") from error
        expected = {"execution_mode": "real", "context_id": context_id, "trace_id": trace_id,
                    "object_id": object_id, "gpu_uuid": gpu_uuid,
                    "hbm_allocation_id": hbm_allocation_id, "bytes": byte_count,
                    "consumer_pid": consumer_pid, "vllm_counter_start": vllm_counter_start,
                    "vllm_counter_end": vllm_counter_end}
        for key, value in expected.items():
            if raw.get(key) != value:
                raise ValueError(f"consumer evidence {key} mismatch")
        consumed_at_ns = int(raw.get("consumed_at_ns", now_ns()))
        return self.evidence.append("GPU_CONSUME", timestamp_ns=consumed_at_ns,
                                    context_id=context_id, trace_id=trace_id,
                                    object_id=object_id, bytes=byte_count, gpu_uuid=gpu_uuid,
                                    hbm_allocation_id=hbm_allocation_id,
                                    consumer_deadline_ns=self._deadline_for(context_id, trace_id, object_id),
                                    consumer_evidence_path=str(evidence_path.resolve()), consumer_pid=consumer_pid,
                                    vllm_counter_start=vllm_counter_start, vllm_counter_end=vllm_counter_end,
                                    simulated=False)

    def _deadline_for(self, context_id: str, trace_id: str, object_id: str) -> int:
        events = self.evidence.read(context_id, trace_id)
        commits = [item for item in events if item.get("event_type") == "HBM_COMMIT" and
                   item.get("object_id") == object_id]
        if not commits:
            raise ValueError("matching HBM commit not found")
        return int(commits[-1]["consumer_deadline_ns"])

    def verify(self, context_id: str, trace_id: str, object_ids: Iterable[str]) -> dict[str, Any]:
        return ClosureValidator.validate(self.evidence.read(context_id, trace_id), self.config.execution_mode,
                                         context_id, trace_id, object_ids)

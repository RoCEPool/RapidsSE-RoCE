from __future__ import annotations

import json
import os
import subprocess
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from .config import RuntimeConfig
from .errors import RealEvidenceRequired
from .util import now_ns, sha256_bytes


@dataclass(frozen=True)
class CommitResult:
    status: str
    object_id: str
    bytes: int
    gpu_uuid: str | None
    hbm_allocation_id: str | None
    committed_at_ns: int
    provider: str
    provider_attestation: str
    raw_evidence_path: str | None


class GpuProvider:
    name = "base"

    def commit(self, plan: dict[str, Any], data_loader: Any, target_gpu: str,
               consumer_deadline_ns: int) -> CommitResult:
        raise NotImplementedError


class SimulationGpuProvider(GpuProvider):
    name = "simulation"

    def __init__(self, config: RuntimeConfig):
        if config.execution_mode != "simulation":
            raise RealEvidenceRequired("simulation provider cannot run in real mode")
        self.config = config

    def commit(self, plan: dict[str, Any], data_loader: Any, target_gpu: str,
               consumer_deadline_ns: int) -> CommitResult:
        data = data_loader()
        if sha256_bytes(data) != plan["checksum"]:
            raise ValueError("simulation SSD read checksum mismatch")
        allocation = f"SIM-HBM-{plan['object_id'][:16]}-{now_ns()}"
        evidence = self.config.evidence_root / "simulation_gpu_provider.jsonl"
        evidence.parent.mkdir(parents=True, exist_ok=True)
        with evidence.open("a", encoding="utf-8") as stream:
            stream.write(json.dumps({"simulation": True, "object_id": plan["object_id"], "bytes": len(data),
                                     "target_gpu": target_gpu, "allocation": allocation}) + "\n")
        return CommitResult("SIMULATED_HBM_COMMIT", plan["object_id"], len(data), target_gpu, allocation,
                            now_ns(), self.name, "SIMULATION_ONLY", str(evidence))


class HostOnlyProvider(GpuProvider):
    name = "posix_host_only"

    def commit(self, plan: dict[str, Any], data_loader: Any, target_gpu: str,
               consumer_deadline_ns: int) -> CommitResult:
        data = data_loader()
        return CommitResult("HOST_BUFFER_ONLY", plan["object_id"], len(data), None, None, now_ns(),
                            self.name, "NOT_HBM", None)


class ExternalCuFileProvider(GpuProvider):
    """Fail-closed JSON protocol for a site cuFile/GDS or vendor DMA helper."""

    name = "external_cufile"

    def __init__(self, config: RuntimeConfig):
        if config.execution_mode != "real":
            raise RealEvidenceRequired("external cuFile provider is real-mode only")
        if not config.gpu_command:
            raise RealEvidenceRequired("gpu.external_command is required for external_cufile")
        self.config = config

    def commit(self, plan: dict[str, Any], data_loader: Any, target_gpu: str,
               consumer_deadline_ns: int) -> CommitResult:
        request = {"schema_version": "ragssd.cufile-request/1.0", "execution_mode": "real",
                   "target_gpu": target_gpu, "consumer_deadline_ns": consumer_deadline_ns, **plan}
        self.config.evidence_root.mkdir(parents=True, exist_ok=True)
        descriptor, request_name = tempfile.mkstemp(prefix="cufile-request-", suffix=".json",
                                                    dir=self.config.evidence_root)
        request_path = Path(request_name)
        try:
            with os.fdopen(descriptor, "w", encoding="utf-8") as stream:
                json.dump(request, stream, ensure_ascii=False, indent=2)
                stream.write("\n")
                stream.flush()
                os.fsync(stream.fileno())
            command = [item.replace("{request}", str(request_path)) for item in self.config.gpu_command]
            if not any("{request}" in item for item in self.config.gpu_command):
                command.append(str(request_path))
            completed = subprocess.run(command, capture_output=True, text=True, timeout=300, check=False)
            if completed.returncode != 0:
                raise RealEvidenceRequired(f"cuFile provider failed rc={completed.returncode}: {completed.stderr[-1000:]}")
            payload = json.loads(completed.stdout)
        finally:
            # Request is retained as raw evidence; do not delete it.
            pass
        required = {"execution_mode": "real", "status": "HBM_COMMIT", "object_id": plan["object_id"]}
        for key, value in required.items():
            if payload.get(key) != value:
                raise RealEvidenceRequired(f"cuFile response {key} mismatch")
        if int(payload.get("bytes", -1)) != int(plan["size"]):
            raise RealEvidenceRequired("cuFile response byte count mismatch")
        if payload.get("checksum") != plan["checksum"]:
            raise RealEvidenceRequired("cuFile response checksum mismatch")
        if payload.get("gpu_uuid") != target_gpu:
            raise RealEvidenceRequired("cuFile response target GPU mismatch")
        if not payload.get("hbm_allocation_id"):
            raise RealEvidenceRequired("cuFile response lacks HBM allocation identity")
        if payload.get("provider_attestation") != "REAL_CUFILE_OR_VENDOR_DMA":
            raise RealEvidenceRequired("cuFile response lacks real provider attestation")
        raw_evidence = payload.get("raw_evidence_path")
        if not raw_evidence or not Path(str(raw_evidence)).is_file():
            raise RealEvidenceRequired("cuFile raw evidence file missing")
        try:
            raw_payload = json.loads(Path(str(raw_evidence)).read_text(encoding="utf-8"))
        except Exception as error:
            raise RealEvidenceRequired(f"cuFile raw evidence is not valid JSON: {error}") from error
        raw_expected = {"execution_mode": "real", "object_id": plan["object_id"],
                        "bytes": int(plan["size"]), "checksum": plan["checksum"],
                        "gpu_uuid": target_gpu, "hbm_allocation_id": payload["hbm_allocation_id"]}
        for key, value in raw_expected.items():
            if raw_payload.get(key) != value:
                raise RealEvidenceRequired(f"cuFile raw evidence {key} mismatch")
        return CommitResult("HBM_COMMIT", plan["object_id"], int(payload["bytes"]), str(payload["gpu_uuid"]),
                            str(payload["hbm_allocation_id"]), int(payload.get("committed_at_ns", now_ns())),
                            self.name, str(payload["provider_attestation"]), str(raw_evidence))


def build_gpu_provider(config: RuntimeConfig) -> GpuProvider:
    if config.gpu_provider == "simulation":
        return SimulationGpuProvider(config)
    if config.gpu_provider == "external_cufile":
        return ExternalCuFileProvider(config)
    if config.gpu_provider in {"disabled", "host_only"}:
        return HostOnlyProvider()
    raise ValueError(f"unsupported gpu.provider: {config.gpu_provider}")

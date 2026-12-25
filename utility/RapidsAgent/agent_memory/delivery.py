from __future__ import annotations

import hashlib
import hmac
import json
import os
import subprocess
import tempfile
import threading
import time
import uuid
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from .config import AgentMemoryConfig
from .errors import IsolationViolation, RealProviderRequired


@dataclass(frozen=True)
class DeliveryInput:
    scope: dict[str, str]
    job_id: str
    context_id: str
    request_id: str
    target_gpu: str
    deadline_ns: int
    pack_object_id: str
    kv_id: str | None
    kv_object_id: str | None
    payload: bytes
    rmdp_closure_id: str
    rmdp_ticket_hash: str
    rmdp_challenge: str


PROVIDER_SIGNED_FIELDS = (
    "execution_mode", "provider_attestation", "rmdp_closure_id", "rmdp_ticket_hash",
    "rmdp_challenge", "scope", "job_id", "context_id", "request_id", "pack_object_id",
    "gpu_uuid", "bytes", "checksum", "dram_buffer_id", "hbm_allocation_id",
    "ssd_read_at_ns", "dram_ready_at_ns", "hbm_commit_at_ns", "consumed_at_ns",
    "vllm_counter_start", "vllm_counter_end", "raw_evidence_path",
)


def decode_hmac_key(raw: str) -> bytes:
    candidate = raw.strip()
    if len(candidate) % 2 == 0:
        try:
            return bytes.fromhex(candidate)
        except ValueError:
            pass
    return candidate.encode("utf-8")


def provider_attestation_payload(result: dict[str, Any]) -> bytes:
    value = {key: result.get(key) for key in PROVIDER_SIGNED_FIELDS}
    return json.dumps(value, ensure_ascii=False, sort_keys=True,
                      separators=(",", ":")).encode("utf-8")


def verify_real_provider_signature(result: dict[str, Any], key: bytes) -> None:
    expected = hmac.new(key, provider_attestation_payload(result), hashlib.sha256).hexdigest()
    actual = result.get("provider_attestation_signature")
    if not isinstance(actual, str) or not hmac.compare_digest(expected, actual):
        raise RealProviderRequired("real GPU provider attestation signature mismatch")


class DeliveryProvider:
    def deliver(self, item: DeliveryInput) -> dict[str, Any]:
        raise NotImplementedError


class SimulationDeliveryProvider(DeliveryProvider):
    """Functional simulation of the hand-off stages; never produces real acceptance evidence."""

    def __init__(self, config: AgentMemoryConfig):
        if config.execution_mode != "simulation":
            raise RealProviderRequired("simulation delivery provider cannot run in real mode")
        self.config = config
        self._lock = threading.Lock()
        self._counter = 0

    def deliver(self, item: DeliveryInput) -> dict[str, Any]:
        ssd_read_at_ns = time.time_ns()
        dram = bytearray(item.payload)
        dram_ready_at_ns = max(time.time_ns(), ssd_read_at_ns + 1)
        checksum = hashlib.sha256(dram).hexdigest()
        dram_buffer_id = f"SIM-DRAM-{item.job_id[:16]}"
        hbm_allocation_id = f"SIM-HBM-{item.job_id[:16]}"
        hbm_commit_at_ns = max(time.time_ns(), dram_ready_at_ns + 1)
        with self._lock:
            counter_start = self._counter
            self._counter += 1
            counter_end = self._counter
        consumed_at_ns = max(time.time_ns(), hbm_commit_at_ns + 1)
        evidence_dir = self.config.evidence_root / "simulation" / "delivery"
        evidence_dir.mkdir(parents=True, exist_ok=True)
        raw_path = evidence_dir / f"{item.job_id}.json"
        payload = {
            "schema_version": "rapids.agent-memory-consumption-evidence/1.0",
            "execution_mode": "simulation",
            "acceptance_claim": "SIMULATION_ONLY_NOT_REAL_GPU_EVIDENCE",
            "provider_attestation": "SIMULATED_SSD_DRAM_HBM_GPU",
            "provider_attestation_signature": "SIMULATION_ONLY_NOT_CRYPTOGRAPHIC",
            "rmdp_closure_id": item.rmdp_closure_id,
            "rmdp_ticket_hash": item.rmdp_ticket_hash,
            "rmdp_challenge": item.rmdp_challenge,
            "scope": item.scope,
            "job_id": item.job_id,
            "context_id": item.context_id,
            "request_id": item.request_id,
            "pack_object_id": item.pack_object_id,
            "kv_id": item.kv_id,
            "kv_object_id": item.kv_object_id,
            "dram_buffer_id": dram_buffer_id,
            "hbm_allocation_id": hbm_allocation_id,
            "gpu_uuid": item.target_gpu,
            "bytes": len(dram),
            "checksum": checksum,
            "ssd_read_at_ns": ssd_read_at_ns,
            "dram_ready_at_ns": dram_ready_at_ns,
            "hbm_commit_at_ns": hbm_commit_at_ns,
            "consumed_at_ns": consumed_at_ns,
            "deadline_ns": item.deadline_ns,
            "deadline_met": consumed_at_ns <= item.deadline_ns,
            "vllm_counter_start": counter_start,
            "vllm_counter_end": counter_end,
        }
        descriptor, temporary = tempfile.mkstemp(prefix=raw_path.name + ".", dir=evidence_dir)
        try:
            with os.fdopen(descriptor, "w", encoding="utf-8") as stream:
                json.dump(payload, stream, ensure_ascii=False, indent=2)
                stream.write("\n")
                stream.flush()
                os.fsync(stream.fileno())
            os.replace(temporary, raw_path)
        finally:
            if os.path.exists(temporary):
                os.unlink(temporary)
        return {**payload, "raw_evidence_path": str(raw_path.resolve())}


class ExternalGpuEvidenceProvider(DeliveryProvider):
    """Fail-closed protocol for a site SSD→DRAM→HBM loader plus live GPU/vLLM consumer."""

    def __init__(self, config: AgentMemoryConfig):
        if config.execution_mode != "real" or not config.delivery_command:
            raise RealProviderRequired("external GPU evidence provider is required in real mode")
        self.config = config
        raw_key = os.environ.get(config.rmdp_provider_key_env, "")
        if not raw_key:
            raise RealProviderRequired(
                f"real GPU provider requires {config.rmdp_provider_key_env} for RMDP attestation")
        self.provider_key = decode_hmac_key(raw_key)
        if len(self.provider_key) < 32:
            raise RealProviderRequired("RMDP provider attestation key must contain at least 32 bytes")

    def deliver(self, item: DeliveryInput) -> dict[str, Any]:
        evidence_dir = self.config.evidence_root / "actual" / "delivery"
        evidence_dir.mkdir(parents=True, exist_ok=True)
        request = {
            "schema_version": "rapids.agent-memory-delivery-request/1.0",
            "execution_mode": "real",
            "scope": item.scope,
            "job_id": item.job_id,
            "context_id": item.context_id,
            "request_id": item.request_id,
            "target_gpu": item.target_gpu,
            "deadline_ns": item.deadline_ns,
            "pack_object_id": item.pack_object_id,
            "kv_id": item.kv_id,
            "kv_object_id": item.kv_object_id,
            "bytes": len(item.payload),
            "checksum": hashlib.sha256(item.payload).hexdigest(),
            "rmdp_closure_id": item.rmdp_closure_id,
            "rmdp_ticket_hash": item.rmdp_ticket_hash,
            "rmdp_challenge": item.rmdp_challenge,
        }
        descriptor, request_name = tempfile.mkstemp(prefix="delivery-request-", suffix=".json", dir=evidence_dir)
        request_path = Path(request_name)
        with os.fdopen(descriptor, "w", encoding="utf-8") as stream:
            json.dump(request, stream, ensure_ascii=False, indent=2)
            stream.write("\n")
            stream.flush()
            os.fsync(stream.fileno())
        command = [part.replace("{request}", str(request_path)) for part in self.config.delivery_command]
        if not any("{request}" in part for part in self.config.delivery_command):
            command.append(str(request_path))
        completed = subprocess.run(command, capture_output=True, text=True, timeout=300, check=False)
        if completed.returncode != 0:
            raise RealProviderRequired(
                f"delivery provider failed rc={completed.returncode}: {completed.stderr[-1000:]}"
            )
        try:
            result = json.loads(completed.stdout)
        except Exception as error:
            raise RealProviderRequired(f"delivery provider returned invalid JSON: {error}") from error
        expected = {
            "execution_mode": "real",
            "status": "GPU_CONSUMED",
            "scope": item.scope,
            "job_id": item.job_id,
            "context_id": item.context_id,
            "request_id": item.request_id,
            "pack_object_id": item.pack_object_id,
            "kv_id": item.kv_id,
            "kv_object_id": item.kv_object_id,
            "gpu_uuid": item.target_gpu,
            "bytes": len(item.payload),
            "checksum": request["checksum"],
            "provider_attestation": "REAL_SSD_DRAM_HBM_GPU",
            "rmdp_closure_id": item.rmdp_closure_id,
            "rmdp_ticket_hash": item.rmdp_ticket_hash,
            "rmdp_challenge": item.rmdp_challenge,
        }
        for key, value in expected.items():
            if result.get(key) != value:
                raise RealProviderRequired(f"delivery response {key} mismatch")
        for key in ("dram_buffer_id", "hbm_allocation_id", "raw_evidence_path"):
            if not result.get(key):
                raise RealProviderRequired(f"delivery response lacks {key}")
        times = [int(result.get(key, 0)) for key in
                 ("ssd_read_at_ns", "dram_ready_at_ns", "hbm_commit_at_ns", "consumed_at_ns")]
        if any(value <= 0 for value in times) or times != sorted(times):
            raise RealProviderRequired("delivery timestamps do not prove SSD→DRAM→HBM→GPU ordering")
        if int(result.get("vllm_counter_end", -1)) <= int(result.get("vllm_counter_start", -1)):
            raise RealProviderRequired("vLLM counter did not advance")
        raw_path = Path(str(result["raw_evidence_path"]))
        if not raw_path.is_file():
            raise RealProviderRequired("raw GPU consumption evidence file is missing")
        try:
            raw = json.loads(raw_path.read_text(encoding="utf-8"))
        except Exception as error:
            raise RealProviderRequired(f"raw GPU evidence is invalid JSON: {error}") from error
        for key, value in expected.items():
            if raw.get(key) != value:
                raise RealProviderRequired(f"raw GPU evidence {key} mismatch")
        for key, value in zip(("ssd_read_at_ns", "dram_ready_at_ns", "hbm_commit_at_ns", "consumed_at_ns"), times):
            if int(raw.get(key, 0)) != value:
                raise RealProviderRequired(f"raw GPU evidence {key} mismatch")
        verify_real_provider_signature(result, self.provider_key)
        if raw.get("provider_attestation_signature") != result.get("provider_attestation_signature"):
            raise RealProviderRequired("raw GPU evidence provider signature mismatch")
        return result


def build_delivery_provider(config: AgentMemoryConfig) -> DeliveryProvider:
    if config.delivery_provider == "simulation":
        return SimulationDeliveryProvider(config)
    if config.delivery_provider == "external_gpu_evidence":
        return ExternalGpuEvidenceProvider(config)
    raise RealProviderRequired(f"unsupported delivery provider: {config.delivery_provider}")


def verify_receipt(receipt: dict[str, Any], *, execution_mode: str, scope: dict[str, str],
                   context_pack: dict[str, Any]) -> dict[str, Any]:
    failures: list[str] = []
    if receipt.get("execution_mode") != execution_mode:
        failures.append("execution_mode mismatch")
    if {key: receipt.get(key) for key in scope} != scope:
        failures.append("scope mismatch")
    if receipt.get("context_id") != context_pack.get("context_id"):
        failures.append("context_id mismatch")
    if receipt.get("request_id") != context_pack.get("request_id"):
        failures.append("request_id mismatch")
    if receipt.get("pack_object_id") != context_pack.get("pack_object_id"):
        failures.append("pack_object_id mismatch")
    if receipt.get("kv_id") != context_pack.get("prefix_kv", {}).get("kv_id"):
        failures.append("kv_id mismatch")
    if receipt.get("kv_object_id") != context_pack.get("prefix_kv", {}).get("kv_object_id"):
        failures.append("kv_object_id mismatch")
    timestamps = [int(receipt.get(key, 0)) for key in
                  ("ssd_read_at_ns", "dram_ready_at_ns", "hbm_commit_at_ns", "consumed_at_ns")]
    if any(value <= 0 for value in timestamps) or timestamps != sorted(timestamps):
        failures.append("stage timestamp order invalid")
    if int(receipt.get("vllm_counter_end", -1)) <= int(receipt.get("vllm_counter_start", -1)):
        failures.append("vLLM counter did not advance")
    if execution_mode == "real" and receipt.get("provider_attestation") != "REAL_SSD_DRAM_HBM_GPU":
        failures.append("real provider attestation missing")
    if execution_mode == "simulation" and receipt.get("provider_attestation") != "SIMULATED_SSD_DRAM_HBM_GPU":
        failures.append("simulation provider attestation mismatch")
    chain = context_pack.get("identity_chain", {})
    for key in ("memory_ids", "content_object_ids", "vector_object_ids"):
        if key not in chain or not isinstance(chain.get(key), list):
            failures.append(f"identity_chain.{key} missing")
    for key in ("prompt_object_id", "profile_version"):
        if not chain.get(key):
            failures.append(f"identity_chain.{key} missing")
    return {
        "status": "PASS" if not failures else "FAIL",
        "failures": failures,
        "closed_loop": not failures,
        "acceptance_claim": "SIMULATION_ONLY" if execution_mode == "simulation" else "REAL_EVIDENCE_VALIDATED",
    }

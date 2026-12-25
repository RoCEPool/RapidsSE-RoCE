from __future__ import annotations

import hashlib
import hmac
import json
import os
import secrets
import tempfile
import threading
import time
import uuid
from contextlib import contextmanager
from pathlib import Path
from typing import Any, Iterator

from .config import AgentMemoryConfig
from .delivery import decode_hmac_key, verify_real_provider_signature
from .errors import ConfigurationError, ProtocolExpired, ProtocolViolation, ReplayDetected

try:
    import fcntl
except ImportError:  # pragma: no cover - the supported deployment target is Linux
    fcntl = None


PROTOCOL_VERSION = "rapids.rmdp/1.0"
STAGES = (
    "DB_COMMITTED",
    "OBJECTS_SEALED",
    "CONTEXT_READY",
    "SSD_READ",
    "DRAM_READY",
    "HBM_COMMITTED",
    "GPU_CONSUMED",
    "E2E_CLOSED",
)


def canonical_bytes(value: Any) -> bytes:
    return json.dumps(value, ensure_ascii=False, sort_keys=True,
                      separators=(",", ":")).encode("utf-8")


def sha256_json(value: Any) -> str:
    return hashlib.sha256(canonical_bytes(value)).hexdigest()


class RmdpProtocol:
    """Persistent signed closure protocol for metadata database→RAGSSD→DRAM→HBM→GPU.

    The ledger is evidence, not a replacement for the metadata database. Each state change is
    HMAC authenticated, hash-linked to its predecessor and atomically persisted.
    """

    def __init__(self, config: AgentMemoryConfig):
        if not config.rmdp_enabled:
            raise ConfigurationError("RMDP cannot be disabled")
        self.config = config
        self.root = config.evidence_root / config.execution_mode / "rmdp"
        self.root.mkdir(parents=True, exist_ok=True)
        self._master_key = self._load_master_key()
        self._provider_key = self._load_provider_key()
        self.key_id = hashlib.sha256(self._master_key).hexdigest()[:16]
        self._thread_lock = threading.RLock()

    def _load_provider_key(self) -> bytes | None:
        if self.config.execution_mode != "real":
            return None
        raw = os.environ.get(self.config.rmdp_provider_key_env, "")
        if not raw:
            raise ConfigurationError(
                f"real mode requires {self.config.rmdp_provider_key_env} for GPU provider attestation")
        key = decode_hmac_key(raw)
        if len(key) < 32:
            raise ConfigurationError("RMDP provider key must contain at least 32 bytes")
        return key

    def _load_master_key(self) -> bytes:
        if self.config.execution_mode == "real":
            raw = os.environ.get(self.config.rmdp_key_env, "")
            if not raw:
                raise ConfigurationError(
                    f"real mode requires {self.config.rmdp_key_env} for RMDP signatures")
            key = self._decode_key(raw)
            if len(key) < 32:
                raise ConfigurationError("RMDP real-mode key must contain at least 32 bytes")
            return key
        key_path = self.root / ".simulation-key"
        if key_path.exists():
            key = bytes.fromhex(key_path.read_text(encoding="ascii").strip())
            if len(key) != 32:
                raise ConfigurationError("simulation RMDP key file is invalid")
            return key
        key = secrets.token_bytes(32)
        descriptor, temporary = tempfile.mkstemp(prefix=".simulation-key.", dir=self.root)
        try:
            os.fchmod(descriptor, 0o600)
            with os.fdopen(descriptor, "w", encoding="ascii") as stream:
                stream.write(key.hex() + "\n")
                stream.flush()
                os.fsync(stream.fileno())
            try:
                os.link(temporary, key_path)
            except FileExistsError:
                return bytes.fromhex(key_path.read_text(encoding="ascii").strip())
            os.chmod(key_path, 0o600)
        finally:
            if os.path.exists(temporary):
                os.unlink(temporary)
        return key

    @staticmethod
    def _decode_key(raw: str) -> bytes:
        candidate = raw.strip()
        if len(candidate) % 2 == 0:
            try:
                return bytes.fromhex(candidate)
            except ValueError:
                pass
        return candidate.encode("utf-8")

    def _stage_key(self, domain: str) -> bytes:
        return hmac.new(self._master_key, ("rmdp:" + domain).encode("utf-8"),
                        hashlib.sha256).digest()

    def _sign(self, domain: str, value: dict[str, Any]) -> str:
        return hmac.new(self._stage_key(domain), canonical_bytes(value), hashlib.sha256).hexdigest()

    def _verify_signature(self, domain: str, value: dict[str, Any], signature: Any) -> None:
        expected = self._sign(domain, value)
        if not isinstance(signature, str) or not hmac.compare_digest(expected, signature):
            raise ProtocolViolation(f"RMDP {domain} signature mismatch")

    def ledger_path(self, closure_id: str) -> Path:
        if len(closure_id) != 32 or any(character not in "0123456789abcdef" for character in closure_id):
            raise ProtocolViolation("invalid RMDP closure_id")
        return self.root / f"{closure_id}.json"

    @contextmanager
    def _locked(self, closure_id: str) -> Iterator[None]:
        lock_path = self.root / f"{closure_id}.lock"
        lock_path.touch(mode=0o600, exist_ok=True)
        with self._thread_lock, lock_path.open("r+") as stream:
            if fcntl is not None:
                fcntl.flock(stream.fileno(), fcntl.LOCK_EX)
            try:
                yield
            finally:
                if fcntl is not None:
                    fcntl.flock(stream.fileno(), fcntl.LOCK_UN)

    def _read(self, closure_id: str) -> dict[str, Any]:
        path = self.ledger_path(closure_id)
        if not path.is_file():
            raise ProtocolViolation("RMDP closure ledger is missing")
        try:
            value = json.loads(path.read_text(encoding="utf-8"))
        except Exception as error:
            raise ProtocolViolation(f"RMDP closure ledger is invalid: {error}") from error
        if not isinstance(value, dict):
            raise ProtocolViolation("RMDP closure ledger is not an object")
        return value

    def _write(self, ledger: dict[str, Any]) -> None:
        path = self.ledger_path(str(ledger["closure_id"]))
        descriptor, temporary = tempfile.mkstemp(prefix=path.name + ".", dir=self.root)
        try:
            with os.fdopen(descriptor, "wb") as stream:
                stream.write(json.dumps(ledger, ensure_ascii=False, sort_keys=True,
                                        indent=2).encode("utf-8") + b"\n")
                stream.flush()
                os.fsync(stream.fileno())
            os.replace(temporary, path)
            os.chmod(path, 0o600)
        finally:
            if os.path.exists(temporary):
                os.unlink(temporary)

    def issue(self, *, scope: dict[str, str], context_id: str, request_id: str,
              deadline_ns: int, target_gpu: str | None, manifest: dict[str, Any]) -> dict[str, Any]:
        issued_at_ns = time.time_ns()
        if deadline_ns <= 0:
            raise ProtocolViolation("RMDP ticket deadline must be a positive timestamp")
        closure_id = uuid.uuid4().hex
        manifest_root = sha256_json(manifest)
        claims = {
            "schema_version": PROTOCOL_VERSION + "/closure-ticket",
            "protocol_version": PROTOCOL_VERSION,
            "closure_id": closure_id,
            "scope": scope,
            "context_id": context_id,
            "request_id": request_id,
            "manifest_root": manifest_root,
            "issued_at_ns": issued_at_ns,
            "expires_at_ns": max(
                issued_at_ns + self.config.rmdp_ticket_ttl_seconds * 1_000_000_000,
                deadline_ns + self.config.rmdp_ticket_ttl_seconds * 1_000_000_000,
            ),
            "deadline_ns": deadline_ns,
            "target_gpu": target_gpu or "UNBOUND",
            "execution_mode": self.config.execution_mode,
            "key_id": self.key_id,
            "policy_version": self.config.rmdp_policy_version,
            "nonce": secrets.token_hex(16),
            "epoch": 1,
        }
        ticket = {**claims, "signature": self._sign("ticket", claims)}
        ticket_hash = sha256_json(ticket)
        ledger = {
            "schema_version": PROTOCOL_VERSION + "/closure-ledger",
            "closure_id": closure_id,
            "ticket": ticket,
            "ticket_hash": ticket_hash,
            "manifest": manifest,
            "current_state": "ISSUED",
            "last_receipt_hash": ticket_hash,
            "next_sequence": 1,
            "reserved_job_id": None,
            "target_gpu": target_gpu or "UNBOUND",
            "target_binding": None,
            "receipts": [],
        }
        with self._locked(closure_id):
            if self.ledger_path(closure_id).exists():
                raise ReplayDetected("RMDP closure_id already exists")
            self._write(ledger)
        return ticket

    def _validate_ticket(self, ticket: dict[str, Any], *, enforce_expiry: bool) -> None:
        signature = ticket.get("signature")
        claims = {key: value for key, value in ticket.items() if key != "signature"}
        self._verify_signature("ticket", claims, signature)
        if ticket.get("protocol_version") != PROTOCOL_VERSION:
            raise ProtocolViolation("RMDP protocol version mismatch")
        if ticket.get("execution_mode") != self.config.execution_mode:
            raise ProtocolViolation("RMDP execution mode mismatch")
        if ticket.get("key_id") != self.key_id:
            raise ProtocolViolation("RMDP key identifier mismatch")
        if enforce_expiry and time.time_ns() > int(ticket.get("expires_at_ns", 0)):
            raise ProtocolExpired("unfinished RMDP closure ticket expired")

    @staticmethod
    def _scope_matches(ticket: dict[str, Any], scope: dict[str, str]) -> bool:
        return ticket.get("scope") == scope

    def _validate_identity(self, ledger: dict[str, Any], *, scope: dict[str, str],
                           context_id: str, request_id: str | None = None) -> None:
        ticket = ledger["ticket"]
        self._validate_ticket(ticket, enforce_expiry=True)
        if not self._scope_matches(ticket, scope):
            raise ProtocolViolation("RMDP identity scope mismatch")
        if ticket.get("context_id") != context_id:
            raise ProtocolViolation("RMDP context_id mismatch")
        if request_id is not None and ticket.get("request_id") != request_id:
            raise ProtocolViolation("RMDP request_id mismatch")
        if sha256_json(ledger.get("manifest")) != ticket.get("manifest_root"):
            raise ProtocolViolation("RMDP manifest root mismatch")
        if sha256_json(ticket) != ledger.get("ticket_hash"):
            raise ProtocolViolation("RMDP ticket hash mismatch")

    def _new_receipt(self, ledger: dict[str, Any], stage: str, event_at_ns: int,
                     evidence: dict[str, Any]) -> dict[str, Any]:
        if stage not in STAGES:
            raise ProtocolViolation(f"unsupported RMDP stage: {stage}")
        sequence = int(ledger["next_sequence"])
        body = {
            "schema_version": PROTOCOL_VERSION + "/stage-receipt",
            "closure_id": ledger["closure_id"],
            "sequence": sequence,
            "stage": stage,
            "event_at_ns": int(event_at_ns),
            "previous_receipt_hash": ledger["last_receipt_hash"],
            "execution_mode": self.config.execution_mode,
            "deadline_met": int(event_at_ns) <= int(ledger["ticket"]["deadline_ns"]),
            "evidence": evidence,
        }
        receipt = {**body, "signature": self._sign("receipt:" + stage, body)}
        receipt_hash = sha256_json(receipt)
        ledger["receipts"].append(receipt)
        ledger["last_receipt_hash"] = receipt_hash
        ledger["next_sequence"] = sequence + 1
        ledger["current_state"] = stage
        return receipt

    def transition_context(self, closure_id: str, stage: str, *, scope: dict[str, str],
                           context_id: str, request_id: str,
                           evidence: dict[str, Any], event_at_ns: int | None = None) -> dict[str, Any]:
        if stage not in STAGES[:3]:
            raise ProtocolViolation("transition_context only accepts pre-delivery stages")
        with self._locked(closure_id):
            ledger = self._read(closure_id)
            self._validate_identity(ledger, scope=scope, context_id=context_id, request_id=request_id)
            expected = STAGES[int(ledger["next_sequence"]) - 1]
            if stage != expected:
                raise ReplayDetected(f"RMDP stage order violation: expected {expected}, received {stage}")
            self._validate_context_evidence(ledger, stage, evidence)
            receipt = self._new_receipt(ledger, stage, event_at_ns or time.time_ns(), evidence)
            self._write(ledger)
            return receipt

    def ensure_context_ready(self, closure_id: str, *, scope: dict[str, str],
                             context_id: str, request_id: str,
                             evidence: dict[str, Any]) -> bool:
        """Close only the durable metadata→CONTEXT_READY crash window.

        OBJECTS_SEALED plus a caller-verified metadata record is the sole
        recoverable predecessor. Other states remain fail-closed. The return
        value tells the caller whether a recovery receipt was appended.
        """
        with self._locked(closure_id):
            ledger = self._read(closure_id)
            self._validate_identity(ledger, scope=scope, context_id=context_id,
                                    request_id=request_id)
            state = str(ledger.get("current_state"))
            if state == "CONTEXT_READY":
                return False
            if state != "OBJECTS_SEALED":
                raise ReplayDetected(
                    f"RMDP Context readiness cannot recover from {state}")
            self._validate_context_evidence(ledger, "CONTEXT_READY", evidence)
            self._new_receipt(ledger, "CONTEXT_READY", time.time_ns(), evidence)
            self._write(ledger)
            return True

    @staticmethod
    def _validate_context_evidence(ledger: dict[str, Any], stage: str,
                                   evidence: dict[str, Any]) -> None:
        if stage == "DB_COMMITTED":
            if not evidence.get("metadata_provider") or not evidence.get("outbox_event_id"):
                raise ProtocolViolation("DB_COMMITTED lacks provider or outbox proof")
        elif stage == "OBJECTS_SEALED":
            for key in ("pack_object_id", "prompt_object_id", "pack_sha256", "manifest_root"):
                if not evidence.get(key):
                    raise ProtocolViolation(f"OBJECTS_SEALED lacks {key}")
            if evidence["manifest_root"] != ledger["ticket"]["manifest_root"]:
                raise ProtocolViolation("OBJECTS_SEALED manifest root mismatch")
        elif stage == "CONTEXT_READY":
            if not evidence.get("context_status") or not evidence.get("pack_object_id"):
                raise ProtocolViolation("CONTEXT_READY lacks metadata proof")

    def reserve_job(self, closure_id: str, *, scope: dict[str, str], context_id: str,
                    request_id: str, job_id: str, target_gpu: str) -> dict[str, Any]:
        if not job_id or not target_gpu:
            raise ProtocolViolation("RMDP delivery reservation requires job_id and target_gpu")
        with self._locked(closure_id):
            ledger = self._read(closure_id)
            self._validate_identity(ledger, scope=scope, context_id=context_id, request_id=request_id)
            if ledger.get("current_state") != "CONTEXT_READY":
                raise ReplayDetected(
                    "RMDP delivery can only be reserved from CONTEXT_READY; current_state=" +
                    str(ledger.get("current_state")))
            if ledger.get("reserved_job_id") is not None:
                raise ReplayDetected("RMDP closure already has a reserved delivery job")
            ticket_target = str(ledger["ticket"].get("target_gpu", "UNBOUND"))
            if ticket_target != "UNBOUND" and ticket_target != target_gpu:
                raise ProtocolViolation("RMDP target GPU differs from signed ticket")
            binding_body = {
                "closure_id": closure_id,
                "ticket_hash": ledger["ticket_hash"],
                "job_id": job_id,
                "target_gpu": target_gpu,
                "bound_at_ns": time.time_ns(),
            }
            ledger["reserved_job_id"] = job_id
            ledger["target_gpu"] = target_gpu
            ledger["target_binding"] = {
                **binding_body,
                "signature": self._sign("target-binding", binding_body),
            }
            self._write(ledger)
            return dict(ledger["target_binding"])

    def release_job(self, closure_id: str, job_id: str) -> None:
        with self._locked(closure_id):
            ledger = self._read(closure_id)
            if ledger.get("current_state") != "CONTEXT_READY":
                return
            if ledger.get("reserved_job_id") == job_id:
                ledger["reserved_job_id"] = None
                ledger["target_binding"] = None
                ledger["target_gpu"] = ledger["ticket"].get("target_gpu", "UNBOUND")
                self._write(ledger)

    def delivery_binding(self, closure_id: str, *, scope: dict[str, str],
                         context_id: str, request_id: str, job_id: str) -> dict[str, str]:
        ledger = self._read(closure_id)
        self._validate_identity(ledger, scope=scope, context_id=context_id, request_id=request_id)
        binding = ledger.get("target_binding")
        if not isinstance(binding, dict) or binding.get("job_id") != job_id:
            raise ProtocolViolation("RMDP delivery binding is missing or belongs to another job")
        signature = binding.get("signature")
        body = {key: value for key, value in binding.items() if key != "signature"}
        self._verify_signature("target-binding", body, signature)
        return {"closure_id": closure_id, "ticket_hash": str(ledger["ticket_hash"]),
                "challenge": str(signature)}

    def commit_delivery_stages(self, closure_id: str, *, scope: dict[str, str],
                               context_id: str, request_id: str, job_id: str,
                               target_gpu: str, pack_object_id: str,
                               result: dict[str, Any]) -> dict[str, Any]:
        with self._locked(closure_id):
            ledger = self._read(closure_id)
            self._validate_identity(ledger, scope=scope, context_id=context_id, request_id=request_id)
            if ledger.get("current_state") != "CONTEXT_READY":
                raise ReplayDetected("RMDP delivery stages are not at CONTEXT_READY")
            if ledger.get("reserved_job_id") != job_id:
                raise ReplayDetected("RMDP job_id is not the reserved one-time delivery")
            if ledger.get("target_gpu") != target_gpu:
                raise ProtocolViolation("RMDP target GPU binding mismatch")
            self._validate_delivery_result(
                ledger, scope, context_id, request_id, job_id, target_gpu, pack_object_id, result)
            times = [int(result[key]) for key in
                     ("ssd_read_at_ns", "dram_ready_at_ns", "hbm_commit_at_ns", "consumed_at_ns")]
            common = {
                "job_id": job_id, "pack_object_id": pack_object_id,
                "bytes": int(result["bytes"]), "checksum": str(result["checksum"]),
                "rmdp_closure_id": closure_id,
                "rmdp_ticket_hash": ledger["ticket_hash"],
                "rmdp_challenge": ledger["target_binding"]["signature"],
            }
            self._new_receipt(ledger, "SSD_READ", times[0], common)
            self._new_receipt(ledger, "DRAM_READY", times[1], {
                **common, "dram_buffer_id": str(result["dram_buffer_id"]),
            })
            self._new_receipt(ledger, "HBM_COMMITTED", times[2], {
                **common, "dram_buffer_id": str(result["dram_buffer_id"]),
                "hbm_allocation_id": str(result["hbm_allocation_id"]),
                "gpu_uuid": str(result["gpu_uuid"]),
            })
            self._new_receipt(ledger, "GPU_CONSUMED", times[3], {
                **common, "dram_buffer_id": str(result["dram_buffer_id"]),
                "hbm_allocation_id": str(result["hbm_allocation_id"]),
                "gpu_uuid": str(result["gpu_uuid"]),
                "vllm_counter_start": int(result["vllm_counter_start"]),
                "vllm_counter_end": int(result["vllm_counter_end"]),
                "provider_attestation": str(result["provider_attestation"]),
                "provider_attestation_signature": str(result.get("provider_attestation_signature", "")),
                "raw_evidence_path": str(result["raw_evidence_path"]),
            })
            self._write(ledger)
            return self.verify_chain(closure_id, expected_scope=scope, expected_context_id=context_id,
                                     enforce_complete=False, _preloaded=ledger)

    def _validate_delivery_result(self, ledger: dict[str, Any], scope: dict[str, str],
                                  context_id: str, request_id: str, job_id: str,
                                  target_gpu: str, pack_object_id: str,
                                  result: dict[str, Any]) -> None:
        expected = {
            "execution_mode": self.config.execution_mode,
            "scope": scope,
            "job_id": job_id,
            "context_id": context_id,
            "request_id": request_id,
            "pack_object_id": pack_object_id,
            "gpu_uuid": target_gpu,
            "provider_attestation": ("REAL_SSD_DRAM_HBM_GPU" if self.config.execution_mode == "real"
                                     else "SIMULATED_SSD_DRAM_HBM_GPU"),
            "rmdp_closure_id": ledger["closure_id"],
            "rmdp_ticket_hash": ledger["ticket_hash"],
            "rmdp_challenge": ledger["target_binding"]["signature"],
        }
        for key, value in expected.items():
            if result.get(key) != value:
                raise ProtocolViolation(f"RMDP delivery {key} mismatch")
        for key in ("dram_buffer_id", "hbm_allocation_id", "raw_evidence_path"):
            if not result.get(key):
                raise ProtocolViolation(f"RMDP delivery lacks {key}")
        byte_count = int(result.get("bytes", 0))
        checksum = str(result.get("checksum", ""))
        if byte_count <= 0 or len(checksum) != 64:
            raise ProtocolViolation("RMDP delivery byte count or checksum is invalid")
        try:
            int(checksum, 16)
        except ValueError as error:
            raise ProtocolViolation("RMDP delivery checksum is not SHA-256") from error
        times = [int(result.get(key, 0)) for key in
                 ("ssd_read_at_ns", "dram_ready_at_ns", "hbm_commit_at_ns", "consumed_at_ns")]
        if any(value <= 0 for value in times) or times != sorted(times):
            raise ProtocolViolation("RMDP delivery timestamps are not ordered")
        if int(result.get("vllm_counter_end", -1)) <= int(result.get("vllm_counter_start", -1)):
            raise ProtocolViolation("RMDP vLLM consumption counter did not advance")
        if self.config.execution_mode == "real":
            if self._provider_key is None:
                raise ProtocolViolation("RMDP real provider key is unavailable")
            try:
                verify_real_provider_signature(result, self._provider_key)
            except Exception as error:
                raise ProtocolViolation(str(error)) from error
        sealed = next((item for item in ledger["receipts"] if item["stage"] == "OBJECTS_SEALED"), None)
        if sealed is None or sealed["evidence"].get("pack_object_id") != pack_object_id:
            raise ProtocolViolation("RMDP delivery is not bound to the sealed Context Pack")

    def close_e2e(self, closure_id: str, *, scope: dict[str, str], context_id: str,
                  request_id: str, job_id: str, receipt_id: str,
                  verification_status: str) -> dict[str, Any]:
        with self._locked(closure_id):
            ledger = self._read(closure_id)
            self._validate_identity(ledger, scope=scope, context_id=context_id, request_id=request_id)
            if ledger.get("current_state") == "E2E_CLOSED":
                final = ledger["receipts"][-1]
                if final["evidence"].get("job_id") == job_id and \
                        final["evidence"].get("receipt_id") == receipt_id:
                    return self.verify_chain(closure_id, expected_scope=scope,
                                             expected_context_id=context_id,
                                             enforce_complete=True, _preloaded=ledger)
                raise ReplayDetected("RMDP closure already finalized by a different receipt")
            if ledger.get("current_state") != "GPU_CONSUMED":
                raise ProtocolViolation("RMDP cannot close before GPU_CONSUMED")
            if ledger.get("reserved_job_id") != job_id:
                raise ProtocolViolation("RMDP final receipt job mismatch")
            if verification_status != "PASS":
                raise ProtocolViolation("RMDP refuses to close a failed consumption receipt")
            self._new_receipt(ledger, "E2E_CLOSED", time.time_ns(), {
                "job_id": job_id,
                "receipt_id": receipt_id,
                "verification_status": verification_status,
                "gpu_receipt_hash": ledger["last_receipt_hash"],
            })
            self._write(ledger)
            return self.verify_chain(closure_id, expected_scope=scope,
                                     expected_context_id=context_id,
                                     enforce_complete=True, _preloaded=ledger)

    def verify_pack(self, pack: dict[str, Any], pack_bytes: bytes, pack_object_id: str,
                    *, expected_scope: dict[str, str]) -> dict[str, Any]:
        rmdp = pack.get("rmdp")
        if not isinstance(rmdp, dict) or not isinstance(rmdp.get("ticket"), dict):
            raise ProtocolViolation("Context Pack lacks an RMDP closure ticket")
        closure_id = str(rmdp.get("closure_id", ""))
        ledger = self._read(closure_id)
        self._validate_identity(ledger, scope=expected_scope,
                                context_id=str(pack.get("context_id")),
                                request_id=str(pack.get("request_id")))
        if rmdp["ticket"] != ledger["ticket"] or rmdp.get("ticket_hash") != ledger["ticket_hash"]:
            raise ProtocolViolation("Context Pack RMDP ticket binding mismatch")
        if rmdp.get("manifest_root") != ledger["ticket"]["manifest_root"]:
            raise ProtocolViolation("Context Pack RMDP manifest binding mismatch")
        sealed = next((item for item in ledger["receipts"] if item["stage"] == "OBJECTS_SEALED"), None)
        if sealed is None:
            raise ProtocolViolation("Context Pack has no OBJECTS_SEALED receipt")
        if sealed["evidence"].get("pack_object_id") != pack_object_id:
            raise ProtocolViolation("Context Pack ObjectID is not sealed by RMDP")
        if sealed["evidence"].get("pack_sha256") != hashlib.sha256(pack_bytes).hexdigest():
            raise ProtocolViolation("Context Pack bytes differ from RMDP seal")
        return self.verify_chain(closure_id, expected_scope=expected_scope,
                                 expected_context_id=str(pack.get("context_id")),
                                 enforce_complete=False, _preloaded=ledger)

    def verify_chain(self, closure_id: str, *, expected_scope: dict[str, str] | None = None,
                     expected_context_id: str | None = None, enforce_complete: bool = False,
                     _preloaded: dict[str, Any] | None = None) -> dict[str, Any]:
        ledger = _preloaded if _preloaded is not None else self._read(closure_id)
        ticket = ledger.get("ticket")
        if not isinstance(ticket, dict):
            raise ProtocolViolation("RMDP ledger ticket is missing")
        self._validate_ticket(ticket, enforce_expiry=False)
        if ledger.get("closure_id") != closure_id or ticket.get("closure_id") != closure_id:
            raise ProtocolViolation("RMDP closure identity mismatch")
        if expected_scope is not None and ticket.get("scope") != expected_scope:
            raise ProtocolViolation("RMDP verification scope mismatch")
        if expected_context_id is not None and ticket.get("context_id") != expected_context_id:
            raise ProtocolViolation("RMDP verification context mismatch")
        if sha256_json(ticket) != ledger.get("ticket_hash"):
            raise ProtocolViolation("RMDP ticket hash changed")
        if sha256_json(ledger.get("manifest")) != ticket.get("manifest_root"):
            raise ProtocolViolation("RMDP manifest changed")
        previous = ledger["ticket_hash"]
        last_time = int(ticket["issued_at_ns"])
        receipts = ledger.get("receipts")
        if not isinstance(receipts, list):
            raise ProtocolViolation("RMDP receipts are invalid")
        for index, receipt in enumerate(receipts, start=1):
            expected_stage = STAGES[index - 1] if index <= len(STAGES) else None
            if receipt.get("sequence") != index or receipt.get("stage") != expected_stage:
                raise ProtocolViolation("RMDP receipt sequence or stage order changed")
            if receipt.get("previous_receipt_hash") != previous:
                raise ProtocolViolation("RMDP receipt previous hash mismatch")
            event_at = int(receipt.get("event_at_ns", 0))
            if event_at < last_time:
                raise ProtocolViolation("RMDP receipt timestamp moved backwards")
            signature = receipt.get("signature")
            body = {key: value for key, value in receipt.items() if key != "signature"}
            self._verify_signature("receipt:" + str(receipt.get("stage")), body, signature)
            previous = sha256_json(receipt)
            last_time = event_at
        expected_state = receipts[-1]["stage"] if receipts else "ISSUED"
        if ledger.get("current_state") != expected_state:
            raise ProtocolViolation("RMDP ledger state does not match receipt chain")
        if ledger.get("last_receipt_hash") != previous:
            raise ProtocolViolation("RMDP ledger tail hash mismatch")
        if int(ledger.get("next_sequence", 0)) != len(receipts) + 1:
            raise ProtocolViolation("RMDP next sequence changed")
        binding = ledger.get("target_binding")
        if binding is not None:
            signature = binding.get("signature")
            body = {key: value for key, value in binding.items() if key != "signature"}
            self._verify_signature("target-binding", body, signature)
            if binding.get("job_id") != ledger.get("reserved_job_id") or \
                    binding.get("target_gpu") != ledger.get("target_gpu"):
                raise ProtocolViolation("RMDP target binding changed")
        closed_loop = len(receipts) == len(STAGES) and expected_state == "E2E_CLOSED"
        if enforce_complete and not closed_loop:
            raise ProtocolViolation("RMDP E2E closure is incomplete")
        return {
            "status": "PASS",
            "protocol_version": PROTOCOL_VERSION,
            "closure_id": closure_id,
            "current_state": expected_state,
            "stages_completed": len(receipts),
            "stages_required": len(STAGES),
            "closed_loop": closed_loop,
            "ticket_hash": ledger["ticket_hash"],
            "last_receipt_hash": previous,
            "key_id": ticket["key_id"],
            "execution_mode": ticket["execution_mode"],
            "deadline_met": all(bool(item.get("deadline_met")) for item in receipts),
        }

    def status(self, closure_id: str) -> dict[str, Any]:
        return self.verify_chain(closure_id, enforce_complete=False)

    def recover_delivery_result(self, closure_id: str, *, scope: dict[str, str],
                                context_id: str, request_id: str, job_id: str) -> dict[str, Any]:
        """Reconstruct an already authenticated provider result after a process crash."""
        ledger = self._read(closure_id)
        self._validate_identity(ledger, scope=scope, context_id=context_id, request_id=request_id)
        if ledger.get("current_state") not in {"GPU_CONSUMED", "E2E_CLOSED"}:
            raise ProtocolViolation("RMDP has no committed GPU delivery to recover")
        if ledger.get("reserved_job_id") != job_id:
            raise ProtocolViolation("RMDP recovery job mismatch")
        by_stage = {item["stage"]: item for item in ledger["receipts"]}
        gpu = by_stage["GPU_CONSUMED"]["evidence"]
        return {
            "execution_mode": self.config.execution_mode,
            "scope": scope,
            "job_id": job_id,
            "context_id": context_id,
            "request_id": request_id,
            "pack_object_id": gpu["pack_object_id"],
            "dram_buffer_id": gpu["dram_buffer_id"],
            "hbm_allocation_id": gpu["hbm_allocation_id"],
            "gpu_uuid": gpu["gpu_uuid"],
            "bytes": gpu["bytes"],
            "checksum": gpu["checksum"],
            "ssd_read_at_ns": by_stage["SSD_READ"]["event_at_ns"],
            "dram_ready_at_ns": by_stage["DRAM_READY"]["event_at_ns"],
            "hbm_commit_at_ns": by_stage["HBM_COMMITTED"]["event_at_ns"],
            "consumed_at_ns": by_stage["GPU_CONSUMED"]["event_at_ns"],
            "vllm_counter_start": gpu["vllm_counter_start"],
            "vllm_counter_end": gpu["vllm_counter_end"],
            "provider_attestation": gpu["provider_attestation"],
            "provider_attestation_signature": gpu["provider_attestation_signature"],
            "raw_evidence_path": gpu["raw_evidence_path"],
            "rmdp_closure_id": gpu["rmdp_closure_id"],
            "rmdp_ticket_hash": gpu["rmdp_ticket_hash"],
            "rmdp_challenge": gpu["rmdp_challenge"],
            "recovered_from_rmdp": True,
        }

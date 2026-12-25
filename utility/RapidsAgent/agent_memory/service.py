from __future__ import annotations

import hashlib
import json
import math
import threading
import time
import uuid
from dataclasses import dataclass
from typing import Any, Iterable

from .config import AgentMemoryConfig, load_config
from .delivery import DeliveryInput, build_delivery_provider, verify_receipt
from .errors import (DeadlineExceeded, DependencyUnavailable, IsolationViolation,
                     NotFound, ProtocolViolation)
from .evidence import EvidenceLog
from .metadata import MetadataStore, ScopeKey
from .object_store import RagssdAgentObjectStore, cosine, decode_vector, encode_vector
from .runtime_contract import RuntimeDependencyContract
from .rmdp import PROTOCOL_VERSION, RmdpProtocol, canonical_bytes


ALLOWED_MEMORY_TYPES = {"episodic", "semantic", "procedural", "preference", "tool_state"}


def _require_identifier(label: str, value: str, *, max_bytes: int = 256) -> str:
    if not isinstance(value, str) or not value.strip() or len(value.encode("utf-8")) > max_bytes:
        raise IsolationViolation(f"invalid {label}")
    if any(ord(character) < 32 for character in value):
        raise IsolationViolation(f"{label} contains control characters")
    return value


@dataclass(frozen=True)
class IdentityScope:
    tenant_id: str
    user_id: str
    agent_id: str
    memory_space_id: str = "default"

    def __post_init__(self) -> None:
        for label, value in (("tenant_id", self.tenant_id), ("user_id", self.user_id),
                             ("agent_id", self.agent_id), ("memory_space_id", self.memory_space_id)):
            if not isinstance(value, str) or not value.strip() or len(value.encode()) > 128:
                raise IsolationViolation(f"invalid {label}")
            if any(ord(character) < 32 for character in value):
                raise IsolationViolation(f"{label} contains control characters")
            # RapidsSE 1.2.0 stops on a doubled quote in a string literal and drops backslashes,
            # and these identifiers are query parameters of every scoped read.
            if "'" in value or "\\" in value:
                raise IsolationViolation(f"{label} contains a quote or backslash")

    def key(self) -> ScopeKey:
        return ScopeKey(self.tenant_id, self.user_id, self.agent_id, self.memory_space_id)


class AgentMemoryService:
    """Python-first user memory and Context Pack service.

    The metadata database stores control/state metadata. RAGSSD stores content, vectors and
    materialized Context Packs. No Rapids VectorDB dependency exists in Phase 1+2.
    """

    def __init__(self, config: AgentMemoryConfig | str):
        self.config = load_config(config) if isinstance(config, str) else config
        self.metadata = MetadataStore(self.config)
        self.objects = RagssdAgentObjectStore(self.config)
        self.evidence = EvidenceLog(self.config)
        self.delivery = build_delivery_provider(self.config)
        self.rmdp = RmdpProtocol(self.config)
        self.dependencies = RuntimeDependencyContract(
            self.config, self.metadata, self.objects, self.evidence)
        try:
            self.dependencies.assert_ready("STARTUP")
        except Exception:
            self.objects.close()
            self.metadata.close()
            raise
        # Keyed guards protect deterministic KV keys and caller-supplied
        # ContextIDs without serializing unrelated users/agents.
        self._guard_lock = threading.RLock()
        self._guards: dict[tuple[str, ...], threading.RLock] = {}

    def _guard_for(self, *parts: str) -> threading.RLock:
        key = tuple(parts)
        with self._guard_lock:
            return self._guards.setdefault(key, threading.RLock())

    def create_instance(self, scope: IdentityScope, retention_seconds: int = 365 * 86400,
                        isolation_level: str = "USER_LOGICAL") -> dict[str, Any]:
        self.dependencies.assert_ready("MEMORY_INSTANCE_CREATE")
        if retention_seconds <= 0:
            raise ValueError("retention_seconds must be positive")
        result = self.metadata.create_instance(scope.key(), self.config.instance_quota_bytes,
                                               retention_seconds, isolation_level)
        self.evidence.append("MEMORY_INSTANCE_READY", **scope.__dict__, isolation_level=isolation_level)
        return result

    def put_memory(self, scope: IdentityScope, content: str, vector: Iterable[float], *,
                   memory_type: str = "semantic", priority: int = 1, token_count: int | None = None,
                   importance_score: float = 1.0, session_id: str | None = None,
                   context_id: str | None = None, permission_scope: str = "private",
                   ttl_seconds: int | None = None, failure_point: str | None = None) -> dict[str, Any]:
        self.dependencies.assert_ready("MEMORY_WRITE_BEGIN")
        if memory_type not in ALLOWED_MEMORY_TYPES:
            raise ValueError(f"unsupported memory_type: {memory_type}")
        if priority not in {0, 1, 2, 3}:
            raise ValueError("priority must be P0..P3 represented by 0..3")
        if not isinstance(content, str) or not content:
            raise ValueError("content must be non-empty text")
        if not math.isfinite(importance_score) or not 0 <= importance_score <= 1:
            raise ValueError("importance_score must be between 0 and 1")
        actual_token_count = token_count if token_count is not None else max(1, len(content) // 4)
        if not isinstance(actual_token_count, int) or actual_token_count <= 0:
            raise ValueError("token_count must be a positive integer")
        if actual_token_count > self.config.max_token_budget:
            raise IsolationViolation("memory token_count exceeds configured Context Pack ceiling")
        memory_id = uuid.uuid4().hex
        created = time.time_ns()
        content_document = {"schema_version": "rapids.agent-memory-object/1.0", "memory_id": memory_id,
                            "scope": scope.__dict__, "memory_type": memory_type, "content": content,
                            "created_at_ns": created}
        content_bytes = json.dumps(content_document, ensure_ascii=False, separators=(",", ":"),
                                   sort_keys=True).encode("utf-8")
        vector_bytes = encode_vector(vector, self.config.vector_dimensions)
        content_path, vector_path = self.objects.paths_for_memory(scope.key(), memory_id)
        expires = created + ttl_seconds * 1_000_000_000 if ttl_seconds is not None else None
        record = {"memory_id": memory_id, "session_id": session_id, "context_id": context_id,
                  "memory_type": memory_type, "priority": priority, "content_path": content_path,
                  "vector_path": vector_path, "vector_dimensions": self.config.vector_dimensions,
                  "token_count": actual_token_count,
                  "byte_count": len(content_bytes) + len(vector_bytes),
                  "importance_score": importance_score, "permission_scope": permission_scope,
                  "created_at_ns": created, "expires_at_ns": expires}
        self.metadata.prepare_memory(scope.key(), record)
        self.dependencies.assert_ready("MEMORY_OBJECT_WRITE")
        self.evidence.append("MEMORY_PREPARING", **scope.__dict__, memory_id=memory_id,
                             bytes=record["byte_count"])
        content_stat = self.objects.write(content_path, content_bytes)
        if failure_point == "after_content_write":
            raise RuntimeError("injected failure after content write")
        vector_stat = self.objects.write(vector_path, vector_bytes)
        if failure_point == "after_vector_write":
            raise RuntimeError("injected failure after vector write")
        checksum = hashlib.sha256(content_bytes).hexdigest()
        self.dependencies.assert_ready("MEMORY_COMMIT")
        committed = self.metadata.commit_memory(scope.key(), memory_id,
                                                str(content_stat["object_id"]),
                                                str(vector_stat["object_id"]), checksum)
        self.evidence.append("MEMORY_COMMITTED", **scope.__dict__, memory_id=memory_id,
                             content_object_id=content_stat["object_id"],
                             vector_object_id=vector_stat["object_id"], checksum=checksum)
        return committed

    def get_memory(self, scope: IdentityScope, memory_id: str) -> dict[str, Any]:
        self.dependencies.assert_ready("MEMORY_READ")
        record = self.metadata.get_memory(scope.key(), memory_id)
        content_bytes = self.objects.read(str(record["content_path"]))
        content_stat = self.objects.stat(str(record["content_path"]))
        vector_stat = self.objects.stat(str(record["vector_path"]))
        if str(content_stat["object_id"]) != str(record["content_object_id"]) or \
                str(vector_stat["object_id"]) != str(record["vector_object_id"]):
            raise IsolationViolation("MemoryID to ObjectID mapping changed")
        if hashlib.sha256(content_bytes).hexdigest() != str(record["checksum"]):
            raise IsolationViolation("memory content checksum changed")
        document = json.loads(content_bytes)
        if document.get("scope") != scope.__dict__:
            raise IsolationViolation("RAGSSD memory scope does not match the metadata database scope")
        return {"metadata": record, "content": document["content"]}

    def delete_memory(self, scope: IdentityScope, memory_id: str) -> dict[str, Any]:
        self.dependencies.assert_ready("MEMORY_DELETE")
        record = self.metadata.tombstone_memory(scope.key(), memory_id)
        self.objects.remove(str(record["content_path"])); self.objects.remove(str(record["vector_path"]))
        self.evidence.append("MEMORY_TOMBSTONED", **scope.__dict__, memory_id=memory_id)
        return {"status": "TOMBSTONED", "memory_id": memory_id}

    def recover_preparing(self, limit: int = 1000) -> dict[str, Any]:
        self.dependencies.assert_ready("RECOVERY")
        completed = aborted = 0
        id_consistency: list[dict[str, Any]] = []
        for record in self.metadata.list_preparing(limit):
            scope = ScopeKey(str(record["tenant_id"]), str(record["user_id"]), str(record["agent_id"]),
                             str(record["memory_space_id"]))
            try:
                content = self.objects.read(str(record["content_path"]))
                self.objects.read(str(record["vector_path"]))
                content_stat = self.objects.stat(str(record["content_path"]))
                vector_stat = self.objects.stat(str(record["vector_path"]))
                checksum = hashlib.sha256(content).hexdigest()
                self.metadata.commit_memory(scope, str(record["memory_id"]),
                                            str(content_stat["object_id"]), str(vector_stat["object_id"]), checksum)
                committed = self.metadata.get_memory(scope, str(record["memory_id"]))
                consistent = (str(committed["memory_id"]) == str(record["memory_id"]) and
                              str(committed["content_object_id"]) == str(content_stat["object_id"]) and
                              str(committed["vector_object_id"]) == str(vector_stat["object_id"]))
                id_consistency.append({"memory_id": record["memory_id"],
                                       "content_object_id": content_stat["object_id"],
                                       "vector_object_id": vector_stat["object_id"],
                                       "consistent": consistent})
                completed += 1
            except NotFound as error:
                self.metadata.abort_memory(scope, str(record["memory_id"]), str(error))
                self.objects.remove(str(record["content_path"])); self.objects.remove(str(record["vector_path"]))
                aborted += 1
        delivery = self.metadata.recover_delivery_jobs(self.config.delivery_max_retries)
        result = {"status": "RECOVERY_COMPLETE", "committed": completed, "aborted": aborted,
                  "id_consistency": id_consistency, "delivery": delivery}
        self.evidence.append("RECOVERY_COMPLETE", **result)
        return result

    def purge_expired(self, scope: IdentityScope, now_ns: int | None = None) -> dict[str, Any]:
        cutoff = now_ns or time.time_ns()
        removed: list[str] = []
        for record in self.metadata.list_memories(scope.key(), limit=self.config.max_memories_per_scan):
            expiry = record.get("expires_at_ns")
            if expiry is not None and int(expiry) <= cutoff:
                self.delete_memory(scope, str(record["memory_id"])); removed.append(str(record["memory_id"]))
        return {"status": "TTL_PURGE_COMPLETE", "removed": removed}

    def put_prefix_kv(self, scope: IdentityScope, context_id: str, model_id: str, prefix_hash: str,
                      payload: bytes, ttl_seconds: int | None = None) -> dict[str, Any]:
        self.dependencies.assert_ready("KV_WRITE_BEGIN")
        _require_identifier("context_id", context_id)
        _require_identifier("model_id", model_id)
        _require_identifier("prefix_hash", prefix_hash)
        if not isinstance(payload, bytes) or not payload:
            raise ValueError("KV payload must be non-empty bytes")
        if len(payload) > self.config.max_prefix_kv_bytes:
            raise IsolationViolation("Prefix KV exceeds configured per-entry byte ceiling")
        digest_input = "|".join((*scope.key().params(), context_id, model_id, prefix_hash)).encode("utf-8")
        kv_id = hashlib.sha256(digest_input).hexdigest()[:32]
        checksum = hashlib.sha256(payload).hexdigest()
        with self._guard_for("kv", *scope.key().params(), kv_id):
            existing = self.metadata.find_kv(scope.key(), context_id, model_id, prefix_hash, required=False)
            if existing is not None:
                if str(existing["checksum"]) != checksum or int(existing["byte_count"]) != len(payload):
                    raise IsolationViolation("KV identity collision with different object content")
                return existing
            path = self.objects.path_for_kv(scope.key(), kv_id)
            stat = self.objects.write(path, payload)
            self.dependencies.assert_ready("KV_METADATA_COMMIT")
            created = time.time_ns()
            record = self.metadata.save_kv(scope.key(), {
                "kv_id": kv_id, "context_id": context_id, "model_id": model_id,
                "prefix_hash": prefix_hash, "kv_path": path, "kv_object_id": str(stat["object_id"]),
                "byte_count": len(payload), "checksum": checksum, "status": "READY",
                "created_at_ns": created,
                "expires_at_ns": created + ttl_seconds * 1_000_000_000 if ttl_seconds is not None else None,
            })
        self.evidence.append("KV_READY", **scope.__dict__, context_id=context_id, kv_id=kv_id,
                             kv_object_id=stat["object_id"], model_id=model_id, prefix_hash=prefix_hash,
                             bytes=len(payload), checksum=checksum)
        return record

    def get_prefix_kv(self, scope: IdentityScope, kv_id: str) -> dict[str, Any]:
        self.dependencies.assert_ready("KV_READ")
        record = self.metadata.get_kv(scope.key(), kv_id)
        if record.get("expires_at_ns") is not None and int(record["expires_at_ns"]) <= time.time_ns():
            raise NotFound("KV entry expired")
        payload = self.objects.read(str(record["kv_path"]))
        stat = self.objects.stat(str(record["kv_path"]))
        if str(stat["object_id"]) != str(record["kv_object_id"]):
            raise IsolationViolation("KV ObjectID does not match SQL metadata")
        if hashlib.sha256(payload).hexdigest() != record["checksum"]:
            raise IsolationViolation("KV checksum does not match SQL metadata")
        return {"metadata": record, "payload": payload}

    def build_context_pack(self, scope: IdentityScope, query_vector: Iterable[float], *,
                           request_id: str, deadline_ns: int, token_budget: int | None = None,
                           target_gpu: str | None = None, context_id: str | None = None,
                           prompt: str = "", model_id: str = "unknown-model",
                           prefix_kv_id: str | None = None, profile_version: str = "phase1+2-v0.4") -> dict[str, Any]:
        self.dependencies.assert_ready("CONTEXT_BUILD_BEGIN")
        if deadline_ns <= time.time_ns():
            raise DeadlineExceeded("Context Pack deadline is already in the past")
        _require_identifier("request_id", request_id)
        _require_identifier("model_id", model_id)
        if context_id is not None:
            _require_identifier("context_id", context_id)
        if not isinstance(prompt, str):
            raise ValueError("prompt must be text")
        if len(prompt.encode("utf-8")) > self.config.max_prompt_bytes:
            raise IsolationViolation("prompt exceeds configured byte ceiling")
        query = list(float(value) for value in query_vector)
        if len(query) != self.config.vector_dimensions:
            raise ValueError(f"query vector must contain exactly {self.config.vector_dimensions} values")
        budget = token_budget if token_budget is not None else self.config.default_token_budget
        if not isinstance(budget, int) or budget <= 0:
            raise ValueError("token_budget must be a positive integer")
        if budget > self.config.max_token_budget:
            raise IsolationViolation("token_budget exceeds configured Context Pack ceiling")
        candidates: list[tuple[int, float, dict[str, Any]]] = []
        expired: list[str] = []
        for record in self.metadata.list_memories(scope.key(), limit=self.config.max_memories_per_scan):
            if time.time_ns() >= deadline_ns:
                break
            if record.get("expires_at_ns") is not None and int(record["expires_at_ns"]) <= time.time_ns():
                expired.append(str(record["memory_id"])); continue
            vector_bytes = self.objects.read(str(record["vector_path"]))
            vector_stat = self.objects.stat(str(record["vector_path"]))
            if str(vector_stat["object_id"]) != str(record["vector_object_id"]):
                raise IsolationViolation("VectorID does not match SQL metadata")
            vector = decode_vector(vector_bytes, self.config.vector_dimensions)
            score = cosine(query, vector) * float(record["importance_score"])
            candidates.append((int(record["priority"]), score, record))
        candidates.sort(key=lambda item: (item[0], -item[1], -int(item[2]["created_at_ns"])))
        selected: list[dict[str, Any]] = []
        dropped: list[dict[str, str]] = []
        tokens = byte_count = 0
        for priority, score, record in candidates[:self.config.top_k]:
            if time.time_ns() >= deadline_ns:
                dropped.append({"memory_id": str(record["memory_id"]), "reason": "DEADLINE"}); continue
            candidate_tokens = int(record["token_count"])
            if tokens + candidate_tokens > budget:
                dropped.append({"memory_id": str(record["memory_id"]), "reason": "TOKEN_BUDGET"}); continue
            content_bytes = self.objects.read(str(record["content_path"]))
            content_stat = self.objects.stat(str(record["content_path"]))
            if str(content_stat["object_id"]) != str(record["content_object_id"]):
                raise IsolationViolation("ObjectID does not match SQL metadata")
            if hashlib.sha256(content_bytes).hexdigest() != str(record["checksum"]):
                raise IsolationViolation("candidate content checksum mismatch")
            document = json.loads(content_bytes)
            if document.get("scope") != scope.__dict__:
                raise IsolationViolation("candidate object crossed identity scope")
            selected.append({"memory_id": record["memory_id"], "memory_type": record["memory_type"],
                             "priority": priority, "score": score, "content": document["content"],
                             "content_object_id": record["content_object_id"],
                             "vector_object_id": record["vector_object_id"], "tokens": candidate_tokens,
                             "bytes": int(record["byte_count"])})
            tokens += candidate_tokens; byte_count += int(record["byte_count"])
        context_id = context_id or uuid.uuid4().hex
        kv_record: dict[str, Any] | None = None
        if prefix_kv_id is not None:
            kv_record = self.metadata.get_kv(scope.key(), prefix_kv_id)
            if str(kv_record["context_id"]) != context_id or str(kv_record["model_id"]) != model_id:
                raise IsolationViolation("Prefix KV context/model does not match Context Pack")
        required_missed = any(next(
            (row[0] for row in candidates if str(row[2]["memory_id"]) == item["memory_id"]), 3) == 0
                              for item in dropped)
        status = "DEGRADED_REQUIRED_MEMORY_MISSED" if required_missed else (
            "DEADLINE_DEGRADED" if any(item["reason"] == "DEADLINE" for item in dropped) else "READY")
        with self._guard_for("context", *scope.key().params(), context_id):
            if self.metadata.get_context_pack(scope.key(), context_id, required=False) is not None:
                raise IsolationViolation("ContextID already exists in the requested identity scope")
            created_at_ns = time.time_ns()
            prompt_document = {"schema_version": "rapids.prompt-object/1.0", "scope": scope.__dict__,
                               "context_id": context_id, "request_id": request_id, "model_id": model_id,
                               "prompt": prompt, "created_at_ns": created_at_ns}
            prompt_path = self.objects.path_for_prompt(scope.key(), context_id)
            manifest = {
                "schema_version": PROTOCOL_VERSION + "/context-manifest",
                "scope": scope.__dict__, "context_id": context_id, "request_id": request_id,
                "model_id": model_id, "deadline_ns": deadline_ns, "profile_version": profile_version,
                "prompt_path": prompt_path,
                "prompt_sha256": hashlib.sha256(canonical_bytes(prompt_document)).hexdigest(),
                "memory_refs": [{"memory_id": item["memory_id"],
                                 "content_object_id": item["content_object_id"],
                                 "vector_object_id": item["vector_object_id"]} for item in selected],
                "kv_ref": ({"kv_id": kv_record["kv_id"], "kv_object_id": kv_record["kv_object_id"]}
                           if kv_record else None),
            }
            ticket = self.rmdp.issue(
                scope=scope.__dict__, context_id=context_id, request_id=request_id,
                deadline_ns=deadline_ns, target_gpu=target_gpu, manifest=manifest)
            closure_id = str(ticket["closure_id"])
            outbox_event_id = self.metadata.add_outbox(
                scope.key(), "RMDP", closure_id, "RMDP_DB_COMMITTED",
                {"context_id": context_id, "request_id": request_id,
                 "manifest_root": ticket["manifest_root"]})
            self.rmdp.transition_context(
                closure_id, "DB_COMMITTED", scope=scope.__dict__, context_id=context_id,
                request_id=request_id,
                evidence={"metadata_provider": self.config.metadata_provider,
                          "outbox_event_id": outbox_event_id})
            prompt_stat = self.objects.write_json(prompt_path, prompt_document)
            decision_id = uuid.uuid4().hex
            action_id = uuid.uuid4().hex
            metric_window_id = uuid.uuid4().hex
            identity_chain = {
            "memory_ids": [item["memory_id"] for item in selected],
            "content_object_ids": [item["content_object_id"] for item in selected],
            "vector_object_ids": [item["vector_object_id"] for item in selected],
            "prompt_object_id": str(prompt_stat["object_id"]),
            "kv_object_id": str(kv_record["kv_object_id"]) if kv_record else None,
            "decision_id": decision_id, "action_id": action_id,
            "metric_window_id": metric_window_id, "profile_version": profile_version,
            "evidence_chain": "ObjectID→DecisionID→ActionID→MetricWindowID→ProfileVersion",
            }
            pack = {"schema_version": "rapids.context-pack/1.1", "execution_mode": self.config.execution_mode,
                "identity_scope": scope.__dict__, "context_id": context_id, "request_id": request_id,
                "created_at_ns": created_at_ns, "deadline_ns": deadline_ns, "target_gpu": target_gpu,
                "model_id": model_id, "prompt": prompt,
                "prompt_object": {"path": prompt_path, "object_id": str(prompt_stat["object_id"])},
                "prefix_kv": ({"kv_id": kv_record["kv_id"], "kv_object_id": kv_record["kv_object_id"],
                                "model_id": kv_record["model_id"], "prefix_hash": kv_record["prefix_hash"]}
                               if kv_record else {}),
                "vector_search": "PYTHON_COSINE_SCAN_NO_RAPIDS_VECTORDB", "top_k": self.config.top_k,
                "token_budget": budget, "selected_tokens": tokens, "selected_bytes": byte_count,
                "selected_memories": selected, "dropped": dropped,
                "expired_not_selected": expired, "status": status,
                "identity_chain": identity_chain,
                "rmdp": {"protocol_version": PROTOCOL_VERSION, "closure_id": closure_id,
                         "ticket_hash": hashlib.sha256(canonical_bytes(ticket)).hexdigest(),
                         "manifest_root": ticket["manifest_root"], "ticket": ticket},
                "delivery_state": "READY"}
            pack_path = self.objects.path_for_context(scope.key(), context_id)
            pack_stat = self.objects.write_json(pack_path, pack)
            pack_bytes = self.objects.read(pack_path)
            self.rmdp.transition_context(
                closure_id, "OBJECTS_SEALED", scope=scope.__dict__, context_id=context_id,
                request_id=request_id,
                evidence={"pack_object_id": str(pack_stat["object_id"]),
                          "prompt_object_id": str(prompt_stat["object_id"]),
                          "pack_sha256": hashlib.sha256(pack_bytes).hexdigest(),
                          "manifest_root": ticket["manifest_root"]})
            self.dependencies.assert_ready("CONTEXT_METADATA_COMMIT")
            self.metadata.save_context_pack(scope.key(), {"context_id": context_id, "request_id": request_id,
                                                      "pack_path": pack_path,
                                                      "pack_object_id": pack_stat["object_id"],
                                                      "selected_count": len(selected),
                                                      "selected_tokens": tokens,
                                                      "selected_bytes": byte_count,
                                                      "deadline_ns": deadline_ns,
                                                      "status": status, "created_at_ns": pack["created_at_ns"],
                                                      "prompt_path": prompt_path,
                                                      "prompt_object_id": str(prompt_stat["object_id"]),
                                                          "kv_id": kv_record["kv_id"] if kv_record else None,
                                                          "kv_object_id": kv_record["kv_object_id"] if kv_record else None})
            self.rmdp.transition_context(
                closure_id, "CONTEXT_READY", scope=scope.__dict__, context_id=context_id,
                request_id=request_id,
                evidence={"context_status": status, "pack_object_id": str(pack_stat["object_id"]),
                          "metadata_provider": self.config.metadata_provider})
        self.evidence.append("CONTEXT_PACK_READY", **scope.__dict__, context_id=context_id,
                             request_id=request_id, pack_object_id=pack_stat["object_id"], status=status,
                             selected_count=len(selected), selected_tokens=tokens, deadline_ns=deadline_ns,
                             delivery_state=pack["delivery_state"], rmdp_closure_id=closure_id,
                             rmdp_state="CONTEXT_READY")
        return {**pack, "pack_path": pack_path, "pack_object_id": pack_stat["object_id"]}

    def load_context_pack(self, scope: IdentityScope, context_id: str) -> dict[str, Any]:
        self.dependencies.assert_ready("CONTEXT_READ")
        record = self.metadata.get_context_pack(scope.key(), context_id)
        pack_stat = self.objects.stat(str(record["pack_path"]))
        prompt_stat = self.objects.stat(str(record["prompt_path"]))
        if str(pack_stat["object_id"]) != str(record["pack_object_id"]):
            raise IsolationViolation("Context Pack ObjectID changed")
        if str(prompt_stat["object_id"]) != str(record["prompt_object_id"]):
            raise IsolationViolation("Prompt ObjectID changed")
        pack_bytes = self.objects.read(str(record["pack_path"]))
        pack = json.loads(pack_bytes)
        if pack.get("identity_scope") != scope.__dict__:
            raise IsolationViolation("Context Pack scope mismatch")
        self.rmdp.verify_pack(pack, pack_bytes, str(record["pack_object_id"]),
                              expected_scope=scope.__dict__)
        if time.time_ns() > int(pack["deadline_ns"]):
            self.evidence.append("CONTEXT_PACK_LATE_READ", **scope.__dict__, context_id=context_id)
        else:
            self.evidence.append("CONTEXT_PACK_HOST_CONSUMED", **scope.__dict__, context_id=context_id,
                                 bytes=record["selected_bytes"])
        return {**pack, "pack_path": record["pack_path"], "pack_object_id": record["pack_object_id"]}

    def enqueue_delivery(self, scope: IdentityScope, context_id: str, *, target_gpu: str,
                         priority: int = 1) -> dict[str, Any]:
        self.dependencies.assert_ready("DEADLINE_ENQUEUE")
        if priority not in {0, 1, 2, 3}:
            raise ValueError("priority must be P0..P3 represented by 0..3")
        if not target_gpu:
            raise ValueError("target_gpu is required")
        context_pack = self.load_context_pack(scope, context_id)
        now = time.time_ns()
        job_id = uuid.uuid4().hex
        closure_id = str(context_pack["rmdp"]["closure_id"])
        recovered_ready = self.rmdp.ensure_context_ready(
            closure_id, scope=scope.__dict__, context_id=context_id,
            request_id=str(context_pack["request_id"]),
            evidence={"context_status": str(context_pack["status"]),
                      "pack_object_id": str(context_pack["pack_object_id"]),
                      "metadata_provider": self.config.metadata_provider})
        if recovered_ready:
            self.evidence.append(
                "RMDP_CONTEXT_READY_RECOVERED", **scope.__dict__, context_id=context_id,
                request_id=str(context_pack["request_id"]), rmdp_closure_id=closure_id,
                recovery_boundary="OBJECTS_SEALED_PLUS_DURABLE_METADATA")
        self.rmdp.reserve_job(
            closure_id, scope=scope.__dict__, context_id=context_id,
            request_id=str(context_pack["request_id"]), job_id=job_id, target_gpu=target_gpu)
        try:
            record = self.metadata.create_delivery_job(scope.key(), {
                "job_id": job_id, "context_id": context_id, "request_id": context_pack["request_id"],
                "target_gpu": target_gpu, "priority": priority,
                "deadline_ns": int(context_pack["deadline_ns"]), "queue_sequence": now,
            }, self.config.delivery_queue_capacity)
        except Exception:
            self.rmdp.release_job(closure_id, job_id)
            raise
        depth = int(self.metadata.health()["active_delivery_jobs"])
        self.evidence.append("DELIVERY_READY", **scope.__dict__, job_id=job_id, context_id=context_id,
                             deadline_ns=context_pack["deadline_ns"], priority=priority, queue_depth=depth,
                             backpressure=depth >= self.config.delivery_high_watermark,
                             rmdp_closure_id=closure_id)
        return {**record, "queue_depth": depth,
                "backpressure": depth >= self.config.delivery_high_watermark}

    def process_next_delivery(self) -> dict[str, Any]:
        try:
            self.dependencies.assert_ready("GPU_DELIVERY_CLAIM")
        except DependencyUnavailable as error:
            return {"status": "DEPENDENCY_BLOCKED", "error": str(error), "continued": True}
        job = self.metadata.claim_next_delivery()
        if job is None:
            return {"status": "QUEUE_EMPTY", "continued": True}
        scope = IdentityScope(str(job["tenant_id"]), str(job["user_id"]), str(job["agent_id"]),
                              str(job["memory_space_id"]))
        try:
            self.metadata.update_delivery_state(scope.key(), str(job["job_id"]), "IN_FLIGHT")
            pack_record = self.metadata.get_context_pack(scope.key(), str(job["context_id"]))
            pack_bytes = self.objects.read(str(pack_record["pack_path"]))
            self.dependencies.assert_ready("GPU_DELIVERY_AFTER_SSD_READ")
            pack = json.loads(pack_bytes)
            if pack.get("identity_scope") != scope.__dict__:
                raise IsolationViolation("delivery Context Pack scope mismatch")
            closure_id = str(pack.get("rmdp", {}).get("closure_id", ""))
            self.rmdp.verify_pack(pack, pack_bytes, str(pack_record["pack_object_id"]),
                                  expected_scope=scope.__dict__)
            kv_bytes = b""
            if pack_record.get("kv_id"):
                kv = self.get_prefix_kv(scope, str(pack_record["kv_id"]))
                if str(kv["metadata"]["context_id"]) != str(job["context_id"]):
                    raise IsolationViolation("delivery KV context mismatch")
                kv_bytes = kv["payload"]
            protocol_state = self.rmdp.status(closure_id)["current_state"]
            if protocol_state == "GPU_CONSUMED":
                result = self.rmdp.recover_delivery_result(
                    closure_id, scope=scope.__dict__, context_id=str(job["context_id"]),
                    request_id=str(job["request_id"]), job_id=str(job["job_id"]))
            else:
                binding = self.rmdp.delivery_binding(
                    closure_id, scope=scope.__dict__, context_id=str(job["context_id"]),
                    request_id=str(job["request_id"]), job_id=str(job["job_id"]))
                result = self.delivery.deliver(DeliveryInput(
                    scope=scope.__dict__, job_id=str(job["job_id"]), context_id=str(job["context_id"]),
                    request_id=str(job["request_id"]), target_gpu=str(job["target_gpu"]),
                    deadline_ns=int(job["deadline_ns"]), pack_object_id=str(pack_record["pack_object_id"]),
                    kv_id=str(pack_record["kv_id"]) if pack_record.get("kv_id") else None,
                    kv_object_id=str(pack_record["kv_object_id"]) if pack_record.get("kv_object_id") else None,
                    payload=pack_bytes + kv_bytes,
                    rmdp_closure_id=binding["closure_id"],
                    rmdp_ticket_hash=binding["ticket_hash"],
                    rmdp_challenge=binding["challenge"],
                ))
                self.rmdp.commit_delivery_stages(
                    closure_id, scope=scope.__dict__, context_id=str(job["context_id"]),
                    request_id=str(job["request_id"]), job_id=str(job["job_id"]),
                    target_gpu=str(job["target_gpu"]), pack_object_id=str(pack_record["pack_object_id"]),
                    result=result)
            receipt = {
                "receipt_id": uuid.uuid4().hex, "job_id": str(job["job_id"]),
                "context_id": str(job["context_id"]), "request_id": str(job["request_id"]),
                "pack_object_id": str(pack_record["pack_object_id"]),
                "kv_id": str(pack_record["kv_id"]) if pack_record.get("kv_id") else None,
                "kv_object_id": str(pack_record["kv_object_id"]) if pack_record.get("kv_object_id") else None,
                "dram_buffer_id": str(result["dram_buffer_id"]),
                "hbm_allocation_id": str(result["hbm_allocation_id"]), "gpu_uuid": str(result["gpu_uuid"]),
                "byte_count": int(result["bytes"]), "checksum": str(result["checksum"]),
                "ssd_read_at_ns": int(result["ssd_read_at_ns"]),
                "dram_ready_at_ns": int(result["dram_ready_at_ns"]),
                "hbm_commit_at_ns": int(result["hbm_commit_at_ns"]),
                "consumed_at_ns": int(result["consumed_at_ns"]),
                "vllm_counter_start": int(result["vllm_counter_start"]),
                "vllm_counter_end": int(result["vllm_counter_end"]),
                "execution_mode": self.config.execution_mode,
                "provider_attestation": str(result["provider_attestation"]),
                "raw_evidence_path": str(result["raw_evidence_path"]), "created_at_ns": time.time_ns(),
            }
            self.dependencies.assert_ready("GPU_RECEIPT_COMMIT")
            saved = self.metadata.save_receipt(scope.key(), receipt)
            evidence_common = {**scope.__dict__, "context_id": job["context_id"], "job_id": job["job_id"],
                               "request_id": job["request_id"], "pack_object_id": pack_record["pack_object_id"],
                               "kv_object_id": pack_record.get("kv_object_id"),
                               "decision_id": pack["identity_chain"]["decision_id"],
                               "action_id": pack["identity_chain"]["action_id"],
                               "metric_window_id": pack["identity_chain"]["metric_window_id"],
                               "profile_version": pack["identity_chain"]["profile_version"]}
            self.evidence.append("SSD_READ_COMPLETE", timestamp_ns=receipt["ssd_read_at_ns"],
                                 bytes=receipt["byte_count"], checksum=receipt["checksum"], **evidence_common)
            self.evidence.append("DRAM_READY", timestamp_ns=receipt["dram_ready_at_ns"],
                                 dram_buffer_id=receipt["dram_buffer_id"], **evidence_common)
            self.evidence.append("HBM_COMMIT", timestamp_ns=receipt["hbm_commit_at_ns"],
                                 hbm_allocation_id=receipt["hbm_allocation_id"],
                                 gpu_uuid=receipt["gpu_uuid"], **evidence_common)
            self.evidence.append("GPU_CONSUME", timestamp_ns=receipt["consumed_at_ns"],
                                 vllm_counter_start=receipt["vllm_counter_start"],
                                 vllm_counter_end=receipt["vllm_counter_end"],
                                 raw_evidence_path=receipt["raw_evidence_path"],
                                 provider_attestation=receipt["provider_attestation"], **evidence_common)
            verified = verify_receipt(saved, execution_mode=self.config.execution_mode,
                                      scope=scope.__dict__, context_pack={**pack,
                                      "pack_object_id": pack_record["pack_object_id"]})
            if verified["status"] != "PASS":
                raise ProtocolViolation("legacy consumption receipt verification failed: " +
                                        "; ".join(verified["failures"]))
            rmdp_verified = self.rmdp.close_e2e(
                closure_id, scope=scope.__dict__, context_id=str(job["context_id"]),
                request_id=str(job["request_id"]), job_id=str(job["job_id"]),
                receipt_id=str(saved["receipt_id"]), verification_status=verified["status"])
            verified = {**verified, "rmdp": rmdp_verified,
                        "closed_loop": bool(verified["closed_loop"] and rmdp_verified["closed_loop"])}
            return {"status": "CONSUMED", "receipt": saved, "verification": verified,
                    "deadline_met": receipt["consumed_at_ns"] <= int(job["deadline_ns"]), "continued": True}
        except DependencyUnavailable as error:
            try:
                self.metadata.update_delivery_state(scope.key(), str(job["job_id"]), "READY", str(error)[:2000])
            except Exception:
                pass
            return {"status": "DEPENDENCY_BLOCKED", "job_id": job["job_id"],
                    "error": str(error), "continued": True}
        except Exception as error:
            current = self.metadata.get_delivery_job(scope.key(), str(job["job_id"]))
            if str(current.get("state")) == "CONSUMED":
                try:
                    recovered_verification = self.verify_consumption_closure(
                        scope, str(job["context_id"]), str(job["job_id"]))
                    if recovered_verification.get("closed_loop") is True:
                        recovered_receipt = self.metadata.get_receipt(scope.key(), str(job["job_id"]))
                        self.evidence.append(
                            "RMDP_CLOSURE_RECOVERED", **scope.__dict__,
                            context_id=job["context_id"], job_id=job["job_id"],
                            original_error=str(error), continued=True)
                        return {"status": "CONSUMED", "receipt": recovered_receipt,
                                "verification": recovered_verification,
                                "deadline_met": int(recovered_receipt["consumed_at_ns"]) <=
                                int(job["deadline_ns"]), "continued": True,
                                "recovered_after_post_receipt_error": True}
                except Exception as recovery_error:
                    error = ProtocolViolation(
                        f"post-receipt error={error}; closure recovery error={recovery_error}")
                self.evidence.append("RMDP_CLOSURE_PENDING", **scope.__dict__,
                                     context_id=job["context_id"], job_id=job["job_id"],
                                     error=str(error), continued=True)
                return {"status": "PROTOCOL_CLOSURE_PENDING", "job_id": job["job_id"],
                        "error": str(error), "continued": True}
            retry = int(current["attempts"]) < self.config.delivery_max_retries
            state = "READY" if retry else "ISOLATED_RETRY_EXHAUSTED"
            self.metadata.update_delivery_state(scope.key(), str(job["job_id"]), state, str(error)[:2000])
            self.evidence.append("DELIVERY_RETRY" if retry else "DELIVERY_ISOLATED", **scope.__dict__,
                                 context_id=job["context_id"], job_id=job["job_id"], attempts=current["attempts"],
                                 error=str(error), continued=True)
            if retry:
                time.sleep(self.config.delivery_retry_backoff_ms / 1000)
            return {"status": "RETRY_SCHEDULED" if retry else "ISOLATED_RETRY_EXHAUSTED",
                    "job_id": job["job_id"], "error": str(error), "continued": True}

    def process_delivery_queue(self, max_jobs: int = 1000) -> dict[str, Any]:
        results: list[dict[str, Any]] = []
        for _ in range(max_jobs):
            result = self.process_next_delivery()
            if result["status"] in {"QUEUE_EMPTY", "DEPENDENCY_BLOCKED"}:
                break
            results.append(result)
        return {"status": "QUEUE_DRAIN_COMPLETE", "processed": len(results),
                "consumed": sum(item["status"] == "CONSUMED" for item in results),
                "continued_after_failures": all(item.get("continued") is True for item in results),
                "results": results}

    def verify_consumption_closure(self, scope: IdentityScope, context_id: str, job_id: str) -> dict[str, Any]:
        pack = self.load_context_pack(scope, context_id)
        receipt = self.metadata.get_receipt(scope.key(), job_id)
        verified = verify_receipt(receipt, execution_mode=self.config.execution_mode,
                                  scope=scope.__dict__, context_pack=pack)
        if verified["status"] != "PASS":
            return {**verified, "rmdp": {"status": "NOT_CLOSED_INVALID_LEGACY_RECEIPT"},
                    "closed_loop": False}
        closure_id = str(pack["rmdp"]["closure_id"])
        rmdp_status = self.rmdp.status(closure_id)
        if rmdp_status["current_state"] == "GPU_CONSUMED":
            rmdp_status = self.rmdp.close_e2e(
                closure_id, scope=scope.__dict__, context_id=context_id,
                request_id=str(pack["request_id"]), job_id=job_id,
                receipt_id=str(receipt["receipt_id"]), verification_status="PASS")
        else:
            rmdp_status = self.rmdp.verify_chain(
                closure_id, expected_scope=scope.__dict__, expected_context_id=context_id,
                enforce_complete=True)
        return {**verified, "rmdp": rmdp_status,
                "closed_loop": bool(verified["closed_loop"] and rmdp_status["closed_loop"])}

    def health(self) -> dict[str, Any]:
        return {"schema_version": "rapids.agent-memory-health/1.0",
                "execution_mode": self.config.execution_mode,
                "metadata_provider": self.config.metadata_provider,
                "object_store_provider": self.config.object_store_provider,
                "rapids_vectordb_enabled": False,
                "vector_provider": "RAGSSD_PYTHON_COSINE_SCAN",
                "context_pack": {"top_k": self.config.top_k,
                                 "dimensions": self.config.vector_dimensions,
                                 "max_token_budget": self.config.max_token_budget,
                                 "max_prompt_bytes": self.config.max_prompt_bytes},
                "kv": {"max_entry_bytes": self.config.max_prefix_kv_bytes},
                "delivery": {"provider": self.config.delivery_provider,
                             "queue_capacity": self.config.delivery_queue_capacity,
                             "high_watermark": self.config.delivery_high_watermark,
                             "max_retries": self.config.delivery_max_retries},
                "rmdp": {"enabled": self.config.rmdp_enabled,
                         "protocol_version": PROTOCOL_VERSION,
                         "policy_version": self.config.rmdp_policy_version,
                         "key_id": self.rmdp.key_id,
                         "ticket_ttl_seconds": self.config.rmdp_ticket_ttl_seconds},
                "metadata": self.metadata.health(),
                "runtime_dependency_contract": self.dependencies.status(),
                "acceptance_claim": "SIMULATION_ONLY" if self.config.execution_mode == "simulation"
                else "REAL_EVIDENCE_REQUIRED_FOR_SSD_DRAM_HBM_GPU_CLAIM"}

    def close(self) -> None:
        self.objects.close(); self.metadata.close()

    def __enter__(self) -> "AgentMemoryService":
        return self

    def __exit__(self, exc_type: object, exc: object, traceback: object) -> None:
        self.close()

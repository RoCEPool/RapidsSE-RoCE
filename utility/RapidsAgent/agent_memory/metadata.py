from __future__ import annotations

import json
import sqlite3
import threading
import time
import uuid
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Iterator

from .config import AgentMemoryConfig
from .errors import IsolationViolation, NotFound, RealProviderRequired
from .jdbc import JdbcBridgeClient


SCOPE_COLUMNS = "tenant_id,user_id,agent_id,memory_space_id"
MEMORY_COLUMNS = (SCOPE_COLUMNS + ",memory_id,session_id,context_id,memory_type,priority,content_path,"
                  "content_object_id,vector_path,vector_object_id,vector_dimensions,token_count,byte_count,"
                  "importance_score,permission_scope,checksum,status,created_at_ns,updated_at_ns,expires_at_ns")
MEMORY_NAMES = MEMORY_COLUMNS.split(",")
PACK_COLUMNS = (SCOPE_COLUMNS + ",context_id,request_id,pack_path,pack_object_id,selected_count,selected_tokens,"
                "selected_bytes,deadline_ns,status,created_at_ns,prompt_path,prompt_object_id,kv_id,kv_object_id")
PACK_NAMES = PACK_COLUMNS.split(",")
KV_COLUMNS = (SCOPE_COLUMNS + ",kv_id,context_id,model_id,prefix_hash,kv_path,kv_object_id,byte_count,checksum,"
              "status,created_at_ns,expires_at_ns")
KV_NAMES = KV_COLUMNS.split(",")
JOB_COLUMNS = (SCOPE_COLUMNS + ",job_id,context_id,request_id,target_gpu,priority,deadline_ns,queue_sequence,state,"
               "attempts,last_error,created_at_ns,updated_at_ns")
JOB_NAMES = JOB_COLUMNS.split(",")
RECEIPT_COLUMNS = (SCOPE_COLUMNS + ",receipt_id,job_id,context_id,request_id,pack_object_id,kv_id,kv_object_id,"
                   "dram_buffer_id,hbm_allocation_id,gpu_uuid,byte_count,checksum,ssd_read_at_ns,dram_ready_at_ns,"
                   "hbm_commit_at_ns,consumed_at_ns,vllm_counter_start,vllm_counter_end,execution_mode,"
                   "provider_attestation,raw_evidence_path,created_at_ns")
RECEIPT_NAMES = RECEIPT_COLUMNS.split(",")


def _now() -> int:
    return time.time_ns()


def _split_sql(script: str) -> list[str]:
    lines = [line for line in script.splitlines() if not line.lstrip().startswith("--")]
    return [statement.strip() for statement in "\n".join(lines).split(";") if statement.strip()]


class SqliteConnection:
    def __init__(self, path: Path):
        path.parent.mkdir(parents=True, exist_ok=True)
        self.connection = sqlite3.connect(path, check_same_thread=False, isolation_level=None)
        self.connection.execute("PRAGMA journal_mode=WAL")
        self.connection.execute("PRAGMA synchronous=FULL")
        self.lock = threading.RLock()

    def execute(self, sql: str, params: tuple[Any, ...] = ()) -> int:
        with self.lock:
            cursor = self.connection.execute(sql, params)
            return max(0, cursor.rowcount)

    def query(self, sql: str, params: tuple[Any, ...] = ()) -> list[list[Any]]:
        with self.lock:
            return [list(row) for row in self.connection.execute(sql, params).fetchall()]

    @contextmanager
    def transaction(self) -> Iterator[None]:
        with self.lock:
            self.connection.execute("BEGIN IMMEDIATE")
            try:
                yield
                self.connection.execute("COMMIT")
            except Exception:
                self.connection.execute("ROLLBACK")
                raise

    def close(self) -> None:
        self.connection.close()


@dataclass(frozen=True)
class ScopeKey:
    tenant_id: str
    user_id: str
    agent_id: str
    memory_space_id: str

    def params(self) -> tuple[str, str, str, str]:
        return self.tenant_id, self.user_id, self.agent_id, self.memory_space_id


class MetadataStore:
    def __init__(self, config: AgentMemoryConfig):
        if config.metadata_provider == "sqlite_simulation":
            if config.execution_mode != "simulation" or config.sqlite_path is None:
                raise RealProviderRequired("SQLite is simulation-only")
            self.sql: SqliteConnection | JdbcBridgeClient = SqliteConnection(config.sqlite_path)
        else:
            if config.execution_mode != "real" or config.jdbc is None:
                raise RealProviderRequired("JDBC metadata database is real-mode only")
            self.sql = JdbcBridgeClient(config.jdbc)
        if config.auto_initialize_schema:
            if not config.schema_path.is_file():
                raise RealProviderRequired(f"schema file not found: {config.schema_path}")
            for statement in _split_sql(config.schema_path.read_text(encoding="utf-8")):
                self.sql.execute(statement)

    def assert_available(self) -> dict[str, Any]:
        rows = self.sql.query("SELECT 1")
        if not rows or int(rows[0][0]) != 1:
            raise RealProviderRequired("metadata provider liveness probe failed")
        return {"provider": "jdbc" if isinstance(self.sql, JdbcBridgeClient)
                else "sqlite_simulation", "status": "READY"}

    @staticmethod
    def _scope_where() -> str:
        return "tenant_id=? AND user_id=? AND agent_id=? AND memory_space_id=?"

    @staticmethod
    def _dictionary(names: list[str], row: list[Any]) -> dict[str, Any]:
        return dict(zip(names, row))

    def create_instance(self, scope: ScopeKey, quota_bytes: int, retention_seconds: int,
                        isolation_level: str = "USER_LOGICAL") -> dict[str, Any]:
        existing = self.get_instance(scope, required=False)
        now = _now()
        if existing:
            return existing
        try:
            self.sql.execute(
                "INSERT INTO am_memory_instance (tenant_id,user_id,agent_id,memory_space_id,isolation_level,"
                "quota_bytes,retention_seconds,used_bytes,status,created_at_ns,updated_at_ns) "
                "VALUES (?,?,?,?,?,?,?,?,?,?,?)",
                (*scope.params(), isolation_level, quota_bytes, retention_seconds, 0, "ACTIVE", now, now))
        except Exception:
            existing = self.get_instance(scope, required=False)
            if not existing:
                raise
        return self.get_instance(scope)

    def get_instance(self, scope: ScopeKey, required: bool = True) -> dict[str, Any] | None:
        names = ["tenant_id", "user_id", "agent_id", "memory_space_id", "isolation_level", "quota_bytes",
                 "retention_seconds", "used_bytes", "status", "created_at_ns", "updated_at_ns"]
        rows = self.sql.query("SELECT " + ",".join(names) + " FROM am_memory_instance WHERE " +
                              self._scope_where(), scope.params())
        if not rows:
            if required:
                raise NotFound("memory instance not found in the requested identity scope")
            return None
        return self._dictionary(names, rows[0])

    def prepare_memory(self, scope: ScopeKey, record: dict[str, Any]) -> None:
        with self.sql.transaction():
            instance = self.get_instance(scope)
            if instance is None or str(instance["status"]) != "ACTIVE":
                raise IsolationViolation("memory instance is not active")
            reserved = int(self.sql.query(
                "SELECT COALESCE(SUM(byte_count),0) FROM am_memory_item WHERE " +
                self._scope_where() + " AND status=?", (*scope.params(), "PREPARING"))[0][0])
            projected = int(instance["used_bytes"]) + reserved + int(record["byte_count"])
            if projected > int(instance["quota_bytes"]):
                raise IsolationViolation("memory instance quota exceeded including concurrent reservations")
            values = (*scope.params(), record["memory_id"], record.get("session_id"), record.get("context_id"),
                      record["memory_type"], record["priority"], record["content_path"], None,
                      record["vector_path"], None, record["vector_dimensions"], record["token_count"],
                      record["byte_count"], record["importance_score"], record["permission_scope"], None,
                      "PREPARING", record["created_at_ns"], record["created_at_ns"], record.get("expires_at_ns"))
            self.sql.execute("INSERT INTO am_memory_item (" + MEMORY_COLUMNS + ") VALUES (" +
                             ",".join("?" for _ in values) + ")", values)
            self.add_outbox(scope, "MEMORY", record["memory_id"], "MEMORY_PREPARING", record)

    def commit_memory(self, scope: ScopeKey, memory_id: str, content_object_id: str,
                      vector_object_id: str, checksum: str) -> dict[str, Any]:
        with self.sql.transaction():
            record = self.get_memory(scope, memory_id, allowed_statuses=("PREPARING", "COMMITTED"))
            if record["status"] == "COMMITTED":
                return record
            changed = self.sql.execute(
                "UPDATE am_memory_item SET content_object_id=?,vector_object_id=?,checksum=?,status=?,updated_at_ns=? "
                "WHERE " + self._scope_where() + " AND memory_id=? AND status=?",
                (content_object_id, vector_object_id, checksum, "COMMITTED", _now(),
                 *scope.params(), memory_id, "PREPARING"))
            if changed != 1:
                raise NotFound("PREPARING memory changed concurrently")
            self.sql.execute("UPDATE am_memory_instance SET used_bytes=used_bytes+?,updated_at_ns=? WHERE " +
                             self._scope_where(), (int(record["byte_count"]), _now(), *scope.params()))
            self.add_outbox(scope, "MEMORY", memory_id, "MEMORY_COMMITTED",
                            {"content_object_id": content_object_id, "vector_object_id": vector_object_id})
        return self.get_memory(scope, memory_id)

    def abort_memory(self, scope: ScopeKey, memory_id: str, reason: str) -> None:
        self.sql.execute("UPDATE am_memory_item SET status=?,updated_at_ns=? WHERE " + self._scope_where() +
                         " AND memory_id=? AND status=?", ("ABORTED", _now(), *scope.params(),
                                                           memory_id, "PREPARING"))
        self.add_outbox(scope, "MEMORY", memory_id, "MEMORY_ABORTED", {"reason": reason})

    def get_memory(self, scope: ScopeKey, memory_id: str,
                   allowed_statuses: tuple[str, ...] = ("COMMITTED",)) -> dict[str, Any]:
        rows = self.sql.query("SELECT " + MEMORY_COLUMNS + " FROM am_memory_item WHERE " +
                              self._scope_where() + " AND memory_id=?", (*scope.params(), memory_id))
        if not rows:
            raise NotFound("memory not found in the requested identity scope")
        result = self._dictionary(MEMORY_NAMES, rows[0])
        if str(result["status"]) not in allowed_statuses:
            raise NotFound(f"memory status is {result['status']}")
        return result

    def list_memories(self, scope: ScopeKey, status: str = "COMMITTED", limit: int = 10000) -> list[dict[str, Any]]:
        rows = self.sql.query("SELECT " + MEMORY_COLUMNS + " FROM am_memory_item WHERE " +
                              self._scope_where() + " AND status=? ORDER BY priority ASC,created_at_ns DESC",
                              (*scope.params(), status))
        return [self._dictionary(MEMORY_NAMES, row) for row in rows[:limit]]

    def list_preparing(self, limit: int = 1000) -> list[dict[str, Any]]:
        rows = self.sql.query("SELECT " + MEMORY_COLUMNS +
                              " FROM am_memory_item WHERE status=? ORDER BY created_at_ns ASC", ("PREPARING",))
        return [self._dictionary(MEMORY_NAMES, row) for row in rows[:limit]]

    def tombstone_memory(self, scope: ScopeKey, memory_id: str) -> dict[str, Any]:
        record = self.get_memory(scope, memory_id)
        with self.sql.transaction():
            self.sql.execute("UPDATE am_memory_item SET status=?,updated_at_ns=? WHERE " + self._scope_where() +
                             " AND memory_id=? AND status=?", ("TOMBSTONED", _now(), *scope.params(),
                                                               memory_id, "COMMITTED"))
            self.sql.execute("UPDATE am_memory_instance SET used_bytes=used_bytes-?,updated_at_ns=? WHERE " +
                             self._scope_where(), (int(record["byte_count"]), _now(), *scope.params()))
            self.add_outbox(scope, "MEMORY", memory_id, "MEMORY_TOMBSTONED", {})
        return record

    def save_context_pack(self, scope: ScopeKey, record: dict[str, Any]) -> None:
        values = (*scope.params(), record["context_id"], record["request_id"], record["pack_path"],
                  record["pack_object_id"], record["selected_count"], record["selected_tokens"],
                  record["selected_bytes"], record["deadline_ns"], record["status"], record["created_at_ns"],
                  record["prompt_path"], record["prompt_object_id"], record.get("kv_id"),
                  record.get("kv_object_id"))
        with self.sql.transaction():
            self.sql.execute("INSERT INTO am_context_pack (" + PACK_COLUMNS + ") VALUES (" +
                             ",".join("?" for _ in values) + ")", values)
            self.add_outbox(scope, "CONTEXT", record["context_id"], "CONTEXT_PACK_READY", record)

    def get_context_pack(self, scope: ScopeKey, context_id: str,
                         required: bool = True) -> dict[str, Any] | None:
        rows = self.sql.query("SELECT " + PACK_COLUMNS + " FROM am_context_pack WHERE " +
                              self._scope_where() + " AND context_id=?", (*scope.params(), context_id))
        if not rows:
            if required:
                raise NotFound("Context Pack not found in the requested identity scope")
            return None
        return self._dictionary(PACK_NAMES, rows[0])

    def save_kv(self, scope: ScopeKey, record: dict[str, Any]) -> dict[str, Any]:
        with self.sql.transaction():
            self.get_instance(scope)
            existing = self.find_kv(scope, record["context_id"], record["model_id"], record["prefix_hash"],
                                    required=False)
            if existing:
                if existing["checksum"] != record["checksum"] or existing["kv_object_id"] != record["kv_object_id"]:
                    raise IsolationViolation("KV identity collision with different object content")
                return existing
            values = (*scope.params(), record["kv_id"], record["context_id"], record["model_id"],
                      record["prefix_hash"], record["kv_path"], record["kv_object_id"], record["byte_count"],
                      record["checksum"], record["status"], record["created_at_ns"], record.get("expires_at_ns"))
            self.sql.execute("INSERT INTO am_kv_entry (" + KV_COLUMNS + ") VALUES (" +
                             ",".join("?" for _ in values) + ")", values)
            self.add_outbox(scope, "KV", record["kv_id"], "KV_READY", record)
        return self.get_kv(scope, record["kv_id"])

    def get_kv(self, scope: ScopeKey, kv_id: str) -> dict[str, Any]:
        rows = self.sql.query("SELECT " + KV_COLUMNS + " FROM am_kv_entry WHERE " + self._scope_where() +
                              " AND kv_id=?", (*scope.params(), kv_id))
        if not rows:
            raise NotFound("KV entry not found in the requested identity scope")
        result = self._dictionary(KV_NAMES, rows[0])
        if result["status"] != "READY":
            raise NotFound(f"KV status is {result['status']}")
        return result

    def find_kv(self, scope: ScopeKey, context_id: str, model_id: str, prefix_hash: str,
                required: bool = True) -> dict[str, Any] | None:
        rows = self.sql.query("SELECT " + KV_COLUMNS + " FROM am_kv_entry WHERE " + self._scope_where() +
                              " AND context_id=? AND model_id=? AND prefix_hash=? AND status=?",
                              (*scope.params(), context_id, model_id, prefix_hash, "READY"))
        if not rows:
            if required:
                raise NotFound("KV entry not found in the requested identity scope")
            return None
        return self._dictionary(KV_NAMES, rows[0])

    def create_delivery_job(self, scope: ScopeKey, record: dict[str, Any], capacity: int) -> dict[str, Any]:
        with self.sql.transaction():
            self.get_context_pack(scope, record["context_id"])
            count = int(self.sql.query("SELECT COUNT(*) FROM am_delivery_job WHERE state IN (?,?,?)",
                                       ("READY", "FILLING", "IN_FLIGHT"))[0][0])
            if count >= capacity:
                raise IsolationViolation("delivery queue capacity exceeded")
            now = _now()
            values = (*scope.params(), record["job_id"], record["context_id"], record["request_id"],
                      record["target_gpu"], record["priority"], record["deadline_ns"], record["queue_sequence"],
                      "READY", 0, None, now, now)
            self.sql.execute("INSERT INTO am_delivery_job (" + JOB_COLUMNS + ") VALUES (" +
                             ",".join("?" for _ in values) + ")", values)
            self.add_outbox(scope, "DELIVERY", record["job_id"], "DELIVERY_READY", record)
        return self.get_delivery_job(scope, record["job_id"])

    def get_delivery_job(self, scope: ScopeKey, job_id: str) -> dict[str, Any]:
        rows = self.sql.query("SELECT " + JOB_COLUMNS + " FROM am_delivery_job WHERE " + self._scope_where() +
                              " AND job_id=?", (*scope.params(), job_id))
        if not rows:
            raise NotFound("delivery job not found in the requested identity scope")
        return self._dictionary(JOB_NAMES, rows[0])

    def claim_next_delivery(self) -> dict[str, Any] | None:
        with self.sql.transaction():
            rows = self.sql.query("SELECT " + JOB_COLUMNS + " FROM am_delivery_job WHERE state=? "
                                  "ORDER BY deadline_ns ASC,priority ASC,queue_sequence ASC", ("READY",))
            if not rows:
                return None
            job = self._dictionary(JOB_NAMES, rows[0])
            changed = self.sql.execute("UPDATE am_delivery_job SET state=?,attempts=attempts+1,updated_at_ns=? WHERE " +
                                       self._scope_where() + " AND job_id=? AND state=?",
                                       ("FILLING", _now(), *ScopeKey(str(job["tenant_id"]), str(job["user_id"]),
                                        str(job["agent_id"]), str(job["memory_space_id"])).params(),
                                        job["job_id"], "READY"))
            if changed != 1:
                return None
        return self.get_delivery_job(ScopeKey(str(job["tenant_id"]), str(job["user_id"]),
                                     str(job["agent_id"]), str(job["memory_space_id"])), str(job["job_id"]))

    def update_delivery_state(self, scope: ScopeKey, job_id: str, state: str,
                              last_error: str | None = None) -> dict[str, Any]:
        changed = self.sql.execute("UPDATE am_delivery_job SET state=?,last_error=?,updated_at_ns=? WHERE " +
                                   self._scope_where() + " AND job_id=?",
                                   (state, last_error, _now(), *scope.params(), job_id))
        if changed != 1:
            raise NotFound("delivery job not found in the requested identity scope")
        return self.get_delivery_job(scope, job_id)

    def recover_delivery_jobs(self, max_retries: int) -> dict[str, int]:
        retry = self.sql.execute("UPDATE am_delivery_job SET state=?,last_error=?,updated_at_ns=? "
                                 "WHERE state IN (?,?) AND attempts<?",
                                 ("READY", "RECOVERED_AFTER_CRASH", _now(), "FILLING", "IN_FLIGHT", max_retries))
        isolated = self.sql.execute("UPDATE am_delivery_job SET state=?,last_error=?,updated_at_ns=? "
                                    "WHERE state IN (?,?) AND attempts>=?",
                                    ("ISOLATED_RETRY_EXHAUSTED", "RECOVERY_RETRY_BUDGET_EXHAUSTED", _now(),
                                     "FILLING", "IN_FLIGHT", max_retries))
        return {"requeued": retry, "isolated": isolated}

    def save_receipt(self, scope: ScopeKey, record: dict[str, Any]) -> dict[str, Any]:
        values = (*scope.params(), *(record[name] for name in RECEIPT_NAMES[4:]))
        with self.sql.transaction():
            self.sql.execute("INSERT INTO am_consumption_receipt (" + RECEIPT_COLUMNS + ") VALUES (" +
                             ",".join("?" for _ in values) + ")", values)
            self.sql.execute("UPDATE am_delivery_job SET state=?,last_error=?,updated_at_ns=? WHERE " +
                             self._scope_where() + " AND job_id=?",
                             ("CONSUMED", None, _now(), *scope.params(), record["job_id"]))
            self.add_outbox(scope, "DELIVERY", record["job_id"], "GPU_CONSUMED", record)
        return self.get_receipt(scope, record["job_id"])

    def get_receipt(self, scope: ScopeKey, job_id: str) -> dict[str, Any]:
        rows = self.sql.query("SELECT " + RECEIPT_COLUMNS + " FROM am_consumption_receipt WHERE " +
                              self._scope_where() + " AND job_id=?", (*scope.params(), job_id))
        if not rows:
            raise NotFound("consumption receipt not found in the requested identity scope")
        return self._dictionary(RECEIPT_NAMES, rows[0])

    def add_outbox(self, scope: ScopeKey, aggregate_type: str, aggregate_id: str,
                   event_type: str, payload: dict[str, Any]) -> str:
        from .run_tags import current
        tag = current.get()
        if tag and tag[0] == scope:
            payload = dict(payload, _ramf_run=tag[1])
        event_id = uuid.uuid4().hex
        values = (event_id, *scope.params(), aggregate_type, aggregate_id, event_type,
                  json.dumps(payload, ensure_ascii=False, separators=(",", ":")), "PENDING", _now(), None)
        self.sql.execute("INSERT INTO am_outbox_event (event_id,tenant_id,user_id,agent_id,memory_space_id,"
                         "aggregate_type,aggregate_id,event_type,payload_json,status,created_at_ns,processed_at_ns) "
                         "VALUES (" + ",".join("?" for _ in values) + ")", values)
        return event_id

    def health(self) -> dict[str, Any]:
        instances = self.sql.query("SELECT COUNT(*) FROM am_memory_instance")
        committed = self.sql.query("SELECT COUNT(*) FROM am_memory_item WHERE status=?", ("COMMITTED",))
        preparing = self.sql.query("SELECT COUNT(*) FROM am_memory_item WHERE status=?", ("PREPARING",))
        kv = self.sql.query("SELECT COUNT(*) FROM am_kv_entry WHERE status=?", ("READY",))
        queued = self.sql.query("SELECT COUNT(*) FROM am_delivery_job WHERE state IN (?,?,?)",
                                ("READY", "FILLING", "IN_FLIGHT"))
        receipts = self.sql.query("SELECT COUNT(*) FROM am_consumption_receipt")
        return {"instances": int(instances[0][0]), "committed_memories": int(committed[0][0]),
                "preparing_memories": int(preparing[0][0]), "ready_kv": int(kv[0][0]),
                "active_delivery_jobs": int(queued[0][0]), "consumption_receipts": int(receipts[0][0])}

    def close(self) -> None:
        self.sql.close()

    def __enter__(self) -> "MetadataStore":
        return self

    def __exit__(self, exc_type: object, exc: object, traceback: object) -> None:
        self.close()

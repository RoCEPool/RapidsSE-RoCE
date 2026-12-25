"""Standalone lifecycle event producer for an existing JDBC session.

Two modes. Immediate (the default for SQLite and for tests): each event is one INSERT and is
visible when the call returns. Batched (the default for a JDBC session): events are queued and
a background thread writes them as multi-row INSERTs, so a task never waits for the database.
On native RapidsSE a batch is one LOAD, which costs about the same as a single-row INSERT.
"""
from contextlib import contextmanager
import atexit
import json
import os
import threading
import time
import uuid
from .service import IdentityScope
from .run_tags import observe_run, current

COLUMNS = ("event_id,tenant_id,user_id,agent_id,memory_space_id,"
           "aggregate_type,aggregate_id,event_type,payload_json,status,created_at_ns")
ROW = "(?,?,?,?,?,?,?,?,?,?,?)"
MAX_BATCH_ROWS = 500          # rows per INSERT
MAX_QUEUED_ROWS = 50_000      # beyond this the database is not keeping up: fail loudly, do not grow
RETRIES = 3
LLM_CALL = "LLM_CALL"       # event type of a recorded model call; kept out of the run views


class EventWriteError(RuntimeError):
    """Events could not be written; the message says how many were lost."""


class EventWriter:
    def __init__(self, db, batch_ms=0):
        """batch_ms == 0 writes each event at once; > 0 queues events and flushes on that interval."""
        self.db = db
        self.metadata = self
        self.batch_ms = batch_ms
        self.stats = dict(events=0, batches=0, largest_batch=0, lost=0, write_seconds=0.0)
        if batch_ms > 0:
            self._queue = []
            self._wake = threading.Condition()
            self._writing = 0
            self._failure = None
            self._closed = False
            self._flush_waiters = 0
            self._thread = threading.Thread(target=self._run, name="ramf-event-writer", daemon=True)
            self._thread.start()

    def add_outbox(self, scope, kind, rid, event, payload):
        mark = current.get()
        if not mark or mark[0] != scope or kind != "RUN":
            raise ValueError("Run scope required")
        body = json.dumps({"_ramf_run": mark[1]}, ensure_ascii=False, separators=(",", ":"))
        if len(body.encode()) > 4000:
            raise ValueError("Run marker exceeds SE VARCHAR limit")
        self._put((uuid.uuid4().hex, *scope.params(), kind, rid, event, body, "PENDING", time.time_ns()))

    def add_llm_call(self, scope, tag, record):
        """One call an agent made to a model: numbers and names only, never prompt or reply text.
        tag is the run marker (run, pod, namespace, uid); record the measured fields."""
        body = json.dumps({**record, "_ramf_run": tag}, ensure_ascii=False, separators=(",", ":"))
        if len(body.encode()) > 4000:
            raise ValueError("Model call record exceeds SE VARCHAR limit")
        self._put((uuid.uuid4().hex, *scope.params(), "LLM", tag.get("run") or "-", LLM_CALL, body, "PENDING", time.time_ns()))

    def _put(self, args):
        if self.batch_ms <= 0:
            count = self.db.execute("INSERT INTO am_outbox_event (" + COLUMNS + ") VALUES " + ROW, args)
            if count != 1:
                raise RuntimeError("SE did not confirm exactly one event")
            self.stats["events"] += 1
            return
        with self._wake:
            self._raise_failure()
            if self._closed:
                raise EventWriteError("Event writer is closed")
            if len(self._queue) >= MAX_QUEUED_ROWS:
                raise EventWriteError("Event queue is full: the database is not accepting events fast enough")
            self._queue.append(args)
            if len(self._queue) >= MAX_BATCH_ROWS:
                self._wake.notify_all()

    # ------------------------------------------------------------------ batched mode

    def _raise_failure(self):
        if self._failure is not None:
            failure, self._failure = self._failure, None
            raise failure

    def _run(self):
        while True:
            with self._wake:
                if not self._queue and not self._closed:
                    self._wake.wait(self.batch_ms / 1000)
                if not self._queue:
                    if self._closed:
                        return
                    continue
                if len(self._queue) < MAX_BATCH_ROWS and not self._closed and not self._flushing():
                    self._wake.wait(self.batch_ms / 1000)      # let a burst gather into one batch
                rows, self._queue = self._queue[:MAX_BATCH_ROWS], self._queue[MAX_BATCH_ROWS:]
                self._writing = len(rows)
            error = None
            started = time.monotonic()
            for attempt in range(RETRIES):
                try:
                    sql = "INSERT INTO am_outbox_event (" + COLUMNS + ") VALUES " + ",".join([ROW] * len(rows))
                    count = self.db.execute(sql, tuple(value for row in rows for value in row))
                    if count != len(rows):
                        raise RuntimeError(f"database confirmed {count} of {len(rows)} events")
                    error = None
                    break
                except Exception as failure:      # the batch is kept and tried again
                    error = failure
                    time.sleep(0.2 * (attempt + 1))
            with self._wake:
                self.stats["write_seconds"] += time.monotonic() - started
                if error is None:
                    self.stats["events"] += len(rows)
                    self.stats["batches"] += 1
                    self.stats["largest_batch"] = max(self.stats["largest_batch"], len(rows))
                else:
                    self.stats["lost"] += len(rows)
                    self._failure = EventWriteError(
                        f"{len(rows)} lifecycle events were not written after {RETRIES} attempts: {error}")
                self._writing = 0
                self._wake.notify_all()

    def _flushing(self):
        return self._flush_waiters > 0

    def flush(self, timeout=60):
        """Blocks until everything queued so far is in the database. Raises if events were lost."""
        if self.batch_ms <= 0:
            return
        deadline = time.monotonic() + timeout
        with self._wake:
            self._flush_waiters += 1
            try:
                self._wake.notify_all()
                while self._queue or self._writing:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0 or not self._thread.is_alive():
                        raise EventWriteError(f"{len(self._queue) + self._writing} lifecycle events are still unwritten")
                    self._wake.wait(min(remaining, 0.5))
                self._raise_failure()
            finally:
                self._flush_waiters -= 1

    def close(self):
        if self.batch_ms <= 0 or self._closed:
            return
        try:
            self.flush()
        finally:
            with self._wake:
                self._closed = True
                self._wake.notify_all()
            self._thread.join(timeout=5)


def default_batch_ms(db):
    """Batched for a JDBC session unless RAMF_EVENT_BATCH_MS=0; immediate for anything else."""
    from .jdbc import JdbcBridgeClient
    if not isinstance(db, JdbcBridgeClient):
        return 0
    value = int(os.getenv("RAMF_EVENT_BATCH_MS", "200"))
    if value < 0 or value > 60_000:
        raise ValueError("RAMF_EVENT_BATCH_MS must be 0 to 60000")
    return value


_writers_lock = threading.Lock()


def writer_for(db):
    """One writer per database session. A batched writer is flushed when the session closes
    and when the process exits."""
    with _writers_lock:
        writer = getattr(db, "_ramf_event_writer", None)
        if writer is None:
            writer = EventWriter(db, default_batch_ms(db))
            try:
                db._ramf_event_writer = writer
            except AttributeError:
                return writer             # a session object that takes no attributes: not shared
            if writer.batch_ms > 0:
                hooks = getattr(db, "close_hooks", None)
                if hooks is not None:
                    hooks.append(writer.close)
                atexit.register(_close_quietly, writer)
        return writer


def _close_quietly(writer):
    try:
        writer.close()
    except Exception as failure:          # at interpreter exit there is nobody to raise to
        print("RAMF event writer:", failure, flush=True)


def flush_events(db):
    """Waits until the lifecycle events queued for this session are written."""
    writer = getattr(db, "_ramf_event_writer", None)
    if writer is not None:
        writer.flush()


@contextmanager
def observed_task(db, run_id=None):
    identity = IdentityScope(*(os.environ[k] for k in (
        "RAMF_TENANT_ID","RAMF_USER_ID","RAMF_AGENT_ID","RAMF_MEMORY_ID")))
    with observe_run(writer_for(db), identity, run_id=run_id) as rid:
        yield rid

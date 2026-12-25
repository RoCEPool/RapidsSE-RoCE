"""One explicit execution scope per agent call. No prompts or exceptions in run markers."""
from contextvars import ContextVar
from contextlib import contextmanager
import os
import uuid

current = ContextVar("ramf_run", default=None)

@contextmanager
def observe_run(service, identity, *, run_id=None, pod=None, namespace=None, uid=None):
    key = identity.key()
    for env, actual in zip(("RAMF_TENANT_ID","RAMF_USER_ID","RAMF_AGENT_ID","RAMF_MEMORY_ID"), key.params()):
        if os.getenv(env) and os.environ[env] != actual:
            raise ValueError("Workspace scope mismatch: " + env)
    rid = run_id or uuid.uuid4().hex
    tag = dict(run=rid, pod=pod or os.getenv("POD_NAME",""), namespace=namespace or os.getenv("POD_NAMESPACE",""),
               uid=uid or os.getenv("POD_UID",""))
    if not isinstance(rid,str) or not rid.strip() or len(rid.encode())>128 or any(len(v)>253 for v in tag.values()):
        raise ValueError("Invalid run metadata")
    token = current.set((key,tag))
    def emit(event):
        service.metadata.add_outbox(key,"RUN",rid,event,{})
    try:
        emit("RUN_STARTED")
        try:
            yield rid
        except BaseException as original:
            try:
                emit("RUN_FAILED")
            except Exception:
                if hasattr(original,"add_note"):
                    original.add_note("RUN_FAILED marker could not be persisted")
            raise
        else:
            emit("RUN_SUCCEEDED")
    finally:
        current.reset(token)

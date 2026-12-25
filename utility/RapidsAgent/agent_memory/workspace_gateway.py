"""Optional public boundary for independent workspace modules.

The Core has no dependency on Coder or Kubernetes.  It exposes only a narrow,
authenticated binding API that validates the Memory Instance before admitting
a workspace.  Bindings are persisted atomically for crash recovery.
"""
from __future__ import annotations

import argparse
import hmac
import json
import os
import re
import tempfile
import threading
import time
import uuid
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

from .service import AgentMemoryService, IdentityScope

SAFE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]{0,127}$")


class BindingRegistry:
    def __init__(self, service: AgentMemoryService, path: Path):
        self.service, self.path = service, path
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self._lock = threading.RLock()
        self._items: dict[str, dict[str, Any]] = {}
        if path.exists():
            payload = json.loads(path.read_text(encoding="utf-8"))
            self._items = {str(x["binding_id"]): x for x in payload.get("bindings", [])
                           if x.get("status") == "BOUND"}

    def _save(self) -> None:
        data = {"schema_version": "rapids.workspace-bindings/1.0",
                "bindings": sorted(self._items.values(), key=lambda x: x["binding_id"])}
        fd, temp = tempfile.mkstemp(prefix=".bindings-", dir=str(self.path.parent))
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as stream:
                json.dump(data, stream, ensure_ascii=False, sort_keys=True, indent=2)
                stream.flush(); os.fsync(stream.fileno())
            os.replace(temp, self.path)
        finally:
            if os.path.exists(temp): os.unlink(temp)

    @staticmethod
    def _validate(body: dict[str, Any]) -> None:
        for key in ("tenant_id", "user_id", "agent_id", "memory_id", "workspace_id", "profile"):
            if not SAFE.fullmatch(str(body.get(key, ""))): raise ValueError(f"invalid {key}")

    def bind(self, body: dict[str, Any]) -> dict[str, Any]:
        self._validate(body)
        scope = IdentityScope(str(body["tenant_id"]), str(body["user_id"]),
                              str(body["agent_id"]), str(body["memory_id"]))
        self.service.dependencies.assert_ready("WORKSPACE_BINDING")
        self.service.metadata.get_instance(scope.key())  # fail closed: exact scope must exist
        with self._lock:
            for item in self._items.values():
                if item["workspace_id"] == body["workspace_id"] and item["status"] == "BOUND":
                    if any(item[k] != body[k] for k in ("tenant_id", "user_id", "agent_id", "memory_id")):
                        raise PermissionError("workspace is already bound to another identity")
                    return item
            result = {**{k: str(body[k]) for k in body}, "binding_id": "bind-" + uuid.uuid4().hex,
                      "status": "BOUND", "created_at_ns": time.time_ns()}
            self._items[result["binding_id"]] = result; self._save()
            self.service.evidence.append("WORKSPACE_RUNTIME_BOUND", **result)
            return result

    def revoke(self, binding_id: str) -> dict[str, Any]:
        with self._lock:
            item = self._items.get(binding_id)
            if not item: raise KeyError("binding not found")
            item["status"] = "REVOKED"; item["revoked_at_ns"] = time.time_ns(); self._save()
            self.service.evidence.append("WORKSPACE_RUNTIME_REVOKED", **item)
            return {"binding_id": binding_id, "status": "REVOKED"}


def handler_factory(registry: BindingRegistry, token: str):
    class Handler(BaseHTTPRequestHandler):
        server_version = "RAMFRuntimeGateway/1.0"
        def log_message(self, *_): return
        def _send(self, status: int, value: dict[str, Any]):
            raw = json.dumps(value, ensure_ascii=False).encode()
            self.send_response(status); self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw))); self.end_headers(); self.wfile.write(raw)
        def _auth(self) -> bool:
            supplied = self.headers.get("Authorization", "")
            expected = "Bearer " + token
            if not hmac.compare_digest(supplied, expected):
                self._send(HTTPStatus.UNAUTHORIZED, {"status": "DENIED"}); return False
            return True
        def do_GET(self):
            if not self._auth(): return
            if self.path == "/v1/health/ready":
                try:
                    health = registry.service.health()
                    self._send(HTTPStatus.OK, {"status": "READY", "core": health,
                                              "contract": "rapids.agent-runtime-gateway/1.0"})
                except Exception as exc: self._send(HTTPStatus.SERVICE_UNAVAILABLE, {"status":"BLOCKED","error":str(exc)})
            else: self._send(HTTPStatus.NOT_FOUND, {"error": "not found"})
        def do_POST(self):
            if not self._auth(): return
            try:
                length = int(self.headers.get("Content-Length", "0"))
                if length <= 0 or length > 65536: raise ValueError("invalid body length")
                body = json.loads(self.rfile.read(length))
                if self.path == "/v1/workspace-bindings": result = registry.bind(body)
                elif self.path.startswith("/v1/workspace-bindings/") and self.path.endswith("/revoke"):
                    result = registry.revoke(self.path.split("/")[3])
                else: self._send(HTTPStatus.NOT_FOUND, {"error":"not found"}); return
                self._send(HTTPStatus.OK, result)
            except PermissionError as exc: self._send(HTTPStatus.FORBIDDEN, {"status":"DENIED","error":str(exc)})
            except KeyError as exc: self._send(HTTPStatus.NOT_FOUND, {"status":"NOT_FOUND","error":str(exc)})
            except Exception as exc: self._send(HTTPStatus.BAD_REQUEST, {"status":"REJECTED","error":str(exc)})
    return Handler


def main(argv=None) -> int:
    p = argparse.ArgumentParser(prog="ramf-runtime-gateway")
    p.add_argument("--config", required=True); p.add_argument("--listen", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8787); p.add_argument("--token-env", default="RAMF_RUNTIME_TOKEN")
    p.add_argument("--state", default="runtime/workspace-bindings.json")
    args = p.parse_args(argv); token = os.environ.get(args.token_env, "")
    if len(token) < 24: raise SystemExit(f"{args.token_env} must contain at least 24 characters")
    with AgentMemoryService(args.config) as service:
        registry = BindingRegistry(service, Path(args.state).resolve())
        server = ThreadingHTTPServer((args.listen, args.port), handler_factory(registry, token))
        try: server.serve_forever()
        except KeyboardInterrupt: pass
        finally: server.server_close()
    return 0


if __name__ == "__main__": raise SystemExit(main())

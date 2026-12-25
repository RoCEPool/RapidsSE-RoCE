"""Records every call an agent makes to a model, by sitting between the agent and the provider.

    python3 -m agent_memory.llm_gateway jdbc|sqlite [--port 8793]

The agent keeps its code and its SDK and only changes the base URL:

    Qwen       http://127.0.0.1:8793/qwen/v1
    DeepSeek   http://127.0.0.1:8793/deepseek/v1
    self-hosted (vLLM, Ollama...)   http://127.0.0.1:8793/local/v1

Each request is passed on unchanged (streaming included) and one LLM_CALL event is written to
am_outbox_event with the agent's identity and run marker: provider, model, tokens in and out,
cached and reasoning tokens, time to first byte, total time, HTTP status, finish reason.
Prompt and reply text are never stored or logged.

The identity is the gateway's own (RAMF_TENANT_ID, RAMF_USER_ID, RAMF_AGENT_ID, RAMF_MEMORY_ID,
POD_NAME, POD_NAMESPACE, POD_UID): one gateway per agent pod, as a sidecar. A request cannot
name another user. Recording never blocks or fails a model call.
"""
import argparse
import http.client
import json
import os
import queue
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

from .ask import PROVIDERS
from .service import IdentityScope

MAX_BODY = 32 * 1024 * 1024
HOP = {"connection", "keep-alive", "proxy-authenticate", "proxy-authorization", "te", "trailers", "transfer-encoding",
       "upgrade", "host", "content-length", "accept-encoding"}


class Upstream:
    """One provider: where it is, and a few kept-alive connections to it."""

    def __init__(self, name, base, key):
        u = urlsplit(base)
        if u.scheme not in ("http", "https") or not u.hostname or u.username or u.password or u.query:
            raise ValueError("Upstream for " + name + " must be http(s)://host[:port][/path]")
        self.name, self.key = name, key
        self.https, self.host, self.port, self.path = u.scheme == "https", u.hostname, u.port, u.path.rstrip("/")
        self.pool = queue.LifoQueue(maxsize=32)

    def connect(self):
        cls = http.client.HTTPSConnection if self.https else http.client.HTTPConnection
        conn = cls(self.host, self.port, timeout=float(os.getenv("RAMF_LLM_TIMEOUT_SECONDS", "600")))
        conn.connect()
        # headers and body go out as two writes; without this the second waits about 40 ms for the first to be acknowledged
        conn.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        return conn

    def request(self, method, path, body, headers):
        """@return (connection, response). A kept-alive connection the provider has closed is replaced once."""
        for fresh in (False, True):
            conn = None
            if not fresh:
                try:
                    conn = self.pool.get_nowait()
                except queue.Empty:
                    fresh = True
            try:
                if conn is None:
                    conn = self.connect()
                conn.request(method, self.path + path, body, headers)
                return conn, conn.getresponse()
            except (http.client.HTTPException, OSError):
                if conn is not None:
                    conn.close()
                if fresh:
                    raise

    def done(self, conn, response):
        """Keeps the connection for the next call when the reply was read to its end."""
        if response.isclosed() and not response.will_close:
            try:
                self.pool.put_nowait(conn)
                return
            except queue.Full:
                pass
        conn.close()


def upstreams():
    out = {}
    for name, p in PROVIDERS.items():
        base = os.getenv("RAMF_LLM_UPSTREAM_" + name.upper()) or (os.getenv("RAMF_LLM_BASE_URL") if name == "local" else "") or p["base"]
        if base:
            out[name] = Upstream(name, base, os.getenv(p["key"], ""))
    return out


def _count(value):
    return value if type(value) is int and value >= 0 else None


def usage_fields(usage):
    """Token counts from an OpenAI-style usage object, including the two providers' own field names."""
    if not isinstance(usage, dict):
        return {}
    d_in = usage.get("prompt_tokens_details") if isinstance(usage.get("prompt_tokens_details"), dict) else {}
    d_out = usage.get("completion_tokens_details") if isinstance(usage.get("completion_tokens_details"), dict) else {}
    cached = _count(d_in.get("cached_tokens"))
    if cached is None:
        cached = _count(usage.get("prompt_cache_hit_tokens"))        # DeepSeek
    fields = dict(prompt_tokens=_count(usage.get("prompt_tokens")), completion_tokens=_count(usage.get("completion_tokens")),
                  total_tokens=_count(usage.get("total_tokens")), cached_tokens=cached, reasoning_tokens=_count(d_out.get("reasoning_tokens")))
    return {k: v for k, v in fields.items() if v is not None}


def _name(value, limit=128):
    """A model name or finish reason as reported: short printable text, or nothing."""
    return value[:limit] if isinstance(value, str) and value.isprintable() else None


class Gateway:
    def __init__(self, writer, tenant, user, space, agent=None, agents=None, tag=None, providers=None, log=None):
        self.writer, self.tenant, self.user, self.space, self.agent = writer, tenant, user, space, agent
        self.agents = list(agents or [])
        self.tag = dict(pod="", namespace="", uid="")
        self.tag.update(tag or {})
        self.providers = upstreams() if providers is None else providers
        self.log = log or (lambda text: print(text, file=sys.stderr, flush=True))
        self.stats = dict(calls=0, recorded=0, not_recorded=0)
        self._lock = threading.Lock()
        IdentityScope(tenant, user, agent or "x", space)                # refuses identifiers RapidsSE cannot take
        for a in self.agents:
            IdentityScope(tenant, user, a, space)

    def agent_for(self, header):
        """The agent a request belongs to: the gateway's own, or one of this user's agents named by the request."""
        if self.agent:
            return self.agent
        if header in self.agents:
            return header
        return None

    def record(self, agent, run, fields):
        with self._lock:
            try:
                self.writer.add_llm_call(IdentityScope(self.tenant, self.user, agent, self.space).key(), dict(self.tag, run=run), fields)
                self.stats["recorded"] += 1
            except Exception as e:      # observation must never break the call it observes
                self.stats["not_recorded"] += 1
                self.log("model call not recorded: " + type(e).__name__ + ": " + str(e)[:200])
            self.stats["calls"] += 1


def handler(gateway):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        server_version = "rapidsagent-llm-gateway"
        sys_version = ""

        def log_message(self, *args):
            pass

        def setup(self):
            super().setup()
            self.request.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

        def reply(self, status, obj):
            data = json.dumps(obj).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            if self.path == "/healthz":
                return self.reply(200, dict(gateway.stats, providers=sorted(gateway.providers), writer=dict(gateway.writer.stats)))
            self.forward("GET")

        def do_POST(self):
            self.forward("POST")

        def forward(self, method):
            started = time.monotonic()
            parts = self.path.split("?", 1)[0].split("/", 3)            # "", provider, "v1", rest
            up = gateway.providers.get(parts[1]) if len(parts) == 4 and parts[2] == "v1" else None
            if up is None:
                self.close_connection = True        # the body was not read: this connection cannot carry another request
                return self.reply(404, {"error": {"message": "Use /<provider>/v1/... with provider one of: " + ", ".join(sorted(gateway.providers))}})
            rest = self.path[len(parts[1]) + 4:]                         # "/chat/completions?..."
            agent = gateway.agent_for(self.headers.get("x-ramf-agent", ""))
            if agent is None:
                self.close_connection = True
                return self.reply(400, {"error": {"message": "Name the agent in the x-ramf-agent header; this user's agents: " + ", ".join(gateway.agents)}})
            run = self.headers.get("x-ramf-run-id", "")
            if len(run.encode()) > 128 or not run.isprintable():
                run = ""
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                length = -1
            if length < 0 or length > MAX_BODY:
                self.close_connection = True
                return self.reply(413 if length > MAX_BODY else 400, {"error": {"message": "Request body must be 0 to %d bytes" % MAX_BODY}})
            body = self.rfile.read(length) if length else b""

            chat = method == "POST" and parts[3].split("?", 1)[0] in ("chat/completions", "completions", "embeddings")
            fields = dict(provider=up.name, stream=False, request_bytes=len(body))
            strip_usage = False
            if chat:
                try:
                    req = json.loads(body)
                    if not isinstance(req, dict):
                        raise ValueError
                    fields["model"] = _name(req.get("model"))
                    if req.get("stream") is True:
                        fields["stream"] = True
                        opts = req.get("stream_options")
                        if not (isinstance(opts, dict) and opts.get("include_usage")):
                            # a streamed reply reports tokens only when asked: ask, and keep the extra chunk from the agent
                            req["stream_options"] = dict(opts if isinstance(opts, dict) else {}, include_usage=True)
                            body = json.dumps(req, ensure_ascii=False, separators=(",", ":")).encode()
                            strip_usage = True
                except ValueError:
                    pass                # not ours to judge: the provider answers it

            headers = {k: v for k, v in self.headers.items() if k.lower() not in HOP and not k.lower().startswith("x-ramf-")}
            headers["Accept-Encoding"] = "identity"
            if up.key and not any(k.lower() == "authorization" for k in headers):
                headers["Authorization"] = "Bearer " + up.key
            if body or method == "POST":
                headers["Content-Length"] = str(len(body))

            status, sent, conn, resp = 0, 0, None, None
            try:
                try:
                    conn, resp = up.request(method, rest, body, headers)
                except (http.client.HTTPException, OSError) as e:
                    fields["error"] = "upstream_unreachable"
                    status = 502
                    return self.reply(502, {"error": {"message": "The gateway cannot reach " + up.name + ": " + type(e).__name__, "type": "gateway_upstream_unreachable"}})
                status = resp.status
                fields["first_byte_ms"] = round((time.monotonic() - started) * 1000, 1)
                streamed = "text/event-stream" in (resp.getheader("Content-Type") or "")
                self.send_response(status)
                for k, v in resp.getheaders():
                    if k.lower() not in HOP and k.lower() not in ("content-encoding", "date", "server"):
                        self.send_header(k, v)
                if streamed:
                    self.send_header("Transfer-Encoding", "chunked")
                    self.end_headers()
                    sent = self.relay_stream(resp, fields, strip_usage)
                else:
                    data = resp.read()
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    sent = len(data)
                    if chat:
                        try:
                            self.note(json.loads(data), fields)
                        except ValueError:
                            pass
                    self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                fields["error"] = "agent_disconnected"
                self.close_connection = True
            except (http.client.HTTPException, OSError):
                fields["error"] = "upstream_interrupted"
                self.close_connection = True
            finally:
                if conn is not None:
                    up.done(conn, resp) if resp is not None and "error" not in fields else conn.close()
                if chat:
                    fields.update(status=status, ok=200 <= status < 300 and "error" not in fields, response_bytes=sent,
                                  latency_ms=round((time.monotonic() - started) * 1000, 1))
                    if not fields["ok"] and "error" not in fields:
                        fields["error"] = "http_%d" % status
                    gateway.record(agent, run, {k: v for k, v in fields.items() if v is not None})

        def note(self, obj, fields):
            """Takes the numbers out of a reply or a stream chunk. Content is not looked at."""
            if not isinstance(obj, dict):
                return
            fields.update(usage_fields(obj.get("usage")))
            if _name(obj.get("model")):
                fields["model"] = _name(obj["model"])
            choices = obj.get("choices")
            for c in choices if isinstance(choices, list) else []:
                if not isinstance(c, dict):
                    continue
                if _name(c.get("finish_reason"), 32):
                    fields["finish_reason"] = _name(c["finish_reason"], 32)
                m = c.get("message") if isinstance(c.get("message"), dict) else c.get("delta") if isinstance(c.get("delta"), dict) else {}
                calls = m.get("tool_calls")
                if isinstance(calls, list):
                    # a streamed tool call arrives in pieces; only the piece that carries its id starts one
                    fields["tool_calls"] = fields.get("tool_calls", 0) + sum(1 for t in calls if isinstance(t, dict) and t.get("id"))

        def relay_stream(self, resp, fields, strip_usage):
            sent, skip_blank = 0, False
            while True:
                line = resp.readline()
                if not line:
                    break
                if line.startswith(b"data:"):
                    text = line[5:].strip()
                    if text and text != b"[DONE]":
                        try:
                            obj = json.loads(text)
                        except ValueError:
                            obj = None
                        self.note(obj, fields)
                        if strip_usage and isinstance(obj, dict) and obj.get("usage") and obj.get("choices") == []:
                            skip_blank = True       # the chunk this gateway asked for, not the agent
                            continue
                elif skip_blank and not line.strip():
                    skip_blank = False
                    continue
                skip_blank = False
                self.wfile.write(b"%x\r\n" % len(line) + line + b"\r\n")
                self.wfile.flush()
                sent += len(line)
            self.wfile.write(b"0\r\n\r\n")
            return sent

    return Handler


def serve(gateway, host, port):
    class Server(ThreadingHTTPServer):
        daemon_threads = True
        request_queue_size = 256
    return Server((host, port), handler(gateway))


def main():
    ap = argparse.ArgumentParser(description="Records each agent's model calls on their way to the provider")
    ap.add_argument("mode", choices=["jdbc", "sqlite"], help="jdbc: write to RapidsSE; sqlite: write to a local file (trial)")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=int(os.getenv("RAMF_LLM_GATEWAY_PORT", "8793")))
    ap.add_argument("--allow-remote", action="store_true", help="listen on a non-loopback address although a provider key is configured")
    opt = ap.parse_args()
    from .observer import ROOT, jdbc
    from .se_events import EventWriter, writer_for
    from pathlib import Path
    user = os.environ["RAMF_USER_ID"]
    roster = json.loads(Path(os.getenv("RAMF_ROSTER", ROOT / "fleet.json")).read_text())
    providers = upstreams()
    if opt.host not in ("127.0.0.1", "localhost", "::1") and any(u.key for u in providers.values()) and not opt.allow_remote:
        sys.exit("Refusing to listen on " + opt.host + ": anyone who reaches this port could spend the configured provider key. Use 127.0.0.1, or --allow-remote.")
    if opt.mode == "jdbc":
        db = jdbc()
        writer = writer_for(db)
    else:
        from .fleet import SqliteConnection
        path = Path(os.getenv("RAMF_LLM_SQLITE", ROOT / "results/llm/calls.db"))
        path.parent.mkdir(parents=True, exist_ok=True)
        db = SqliteConnection(path)
        try:
            db.execute((ROOT / "sql/003_se_observer.sql").read_text())
        except Exception:
            pass                        # the table is there from an earlier run
        writer = EventWriter(db)
    gateway = Gateway(writer, os.environ["RAMF_TENANT_ID"], user, os.getenv("RAMF_MEMORY_ID", "default"), os.getenv("RAMF_AGENT_ID") or None,
                      roster.get(user, []), dict(pod=os.getenv("POD_NAME", ""), namespace=os.getenv("POD_NAMESPACE", ""), uid=os.getenv("POD_UID", "")), providers)
    server = serve(gateway, opt.host, opt.port)
    print("model gateway on http://%s:%d for user %s, agent %s; providers: %s" % (opt.host, server.server_address[1], user, gateway.agent or "from x-ramf-agent", ", ".join(sorted(providers))), file=sys.stderr, flush=True)
    import signal
    def stop(*_):
        raise KeyboardInterrupt      # Kubernetes stops a sidecar with SIGTERM: leave through the same path, which writes what is queued
    signal.signal(signal.SIGTERM, stop)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        writer.close()
        db.close()


if __name__ == "__main__":
    main()

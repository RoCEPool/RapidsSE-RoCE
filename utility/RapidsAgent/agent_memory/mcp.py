"""MCP server over stdio for the agent observer: the tools of agent_memory.insight.

    python3 -m agent_memory.mcp demo|jdbc [--admin]

Speaks both eras of the Model Context Protocol on the same process:
  * 2026-07-28: no handshake; every request carries its protocol version in _meta; server/discover.
  * 2025-11-25 and earlier: the initialize handshake.
One JSON-RPC message per line on standard input and output; logs go to standard error.
"""
import argparse
import json
import sys

from . import insight

SERVER = {"name": "rapidsagent-observer", "version": "0.9.4"}
MODERN = ["2026-07-28"]
LEGACY = ["2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"]
META = "io.modelcontextprotocol/"


class RpcError(Exception):
    def __init__(self, code, message, data=None):
        super().__init__(message)
        self.code, self.data = code, data


class Server:
    def __init__(self, scope):
        self.scope = scope
        self.legacy = None          # the protocol version an initialize request selected for this process

    # ---- requests

    def tools_list(self):
        return {"tools": [{"name": t["name"], "description": t["description"], "inputSchema": t["schema"],
                           "annotations": {"readOnlyHint": True, "openWorldHint": False}} for t in insight.TOOLS]}

    def tools_call(self, params):
        name = params.get("name")
        if not isinstance(name, str) or name not in insight.BY_NAME:
            raise RpcError(-32602, "Unknown tool: " + str(name)[:80])
        try:
            text, failed = insight.call(self.scope, name, params.get("arguments")), False
        except insight.ToolError as e:
            text, failed = str(e), True
        except Exception as e:      # the database is unreachable, and the like: the model should see that, not a crash
            print("tool " + name + " failed: " + repr(e), file=sys.stderr, flush=True)
            text, failed = "The observer could not read its database: " + type(e).__name__, True
        return {"content": [{"type": "text", "text": text}], "isError": failed}

    def handle(self, msg):
        """@return the response object, or None for a notification."""
        if not isinstance(msg, dict) or msg.get("jsonrpc") != "2.0" or not isinstance(msg.get("method"), str):
            return _error(msg.get("id") if isinstance(msg, dict) else None, -32600, "Invalid request")
        method, rid = msg["method"], msg.get("id")
        if "id" not in msg:
            return None             # notifications (initialized, cancelled) need no action here
        if isinstance(rid, bool) or not isinstance(rid, (str, int)):
            return _error(None, -32600, "Invalid request id")
        params = msg.get("params", {})
        if not isinstance(params, dict):
            return _error(rid, -32602, "params must be an object")
        try:
            meta = params.get("_meta") if isinstance(params.get("_meta"), dict) else {}
            if method == "initialize":
                asked = params.get("protocolVersion")
                self.legacy = asked if asked in LEGACY else LEGACY[0]
                return _ok(rid, {"protocolVersion": self.legacy, "capabilities": {"tools": {}}, "serverInfo": SERVER,
                                 "instructions": insight.INSTRUCTIONS})
            modern = META + "protocolVersion" in meta
            if modern:
                version = meta[META + "protocolVersion"]
                if version not in MODERN:
                    raise RpcError(-32022, "Unsupported protocol version", {"supported": MODERN + LEGACY, "requested": version})
                if not isinstance(meta.get(META + "clientCapabilities"), dict):
                    raise RpcError(-32602, "Missing _meta." + META + "clientCapabilities")
            elif self.legacy is None:
                # neither era was chosen: a modern request must say its version (also the answer a discover probe needs)
                raise RpcError(-32602, "Missing _meta." + META + "protocolVersion (this server supports " + ", ".join(MODERN + LEGACY) + ")")
            if method == "server/discover" and modern:
                result = {"supportedVersions": MODERN, "capabilities": {"tools": {}}, "instructions": insight.INSTRUCTIONS}
            elif method == "ping":
                result = {}
            elif method == "tools/list":
                result = self.tools_list()
            elif method == "tools/call":
                result = self.tools_call(params)
            else:
                raise RpcError(-32601, "Method not found: " + method[:80])
            if modern:
                result["resultType"] = "complete"
                result["_meta"] = {META + "serverInfo": SERVER}
            return _ok(rid, result)
        except RpcError as e:
            return _error(rid, e.code, str(e), e.data)


def _ok(rid, result):
    return {"jsonrpc": "2.0", "id": rid, "result": result}


def _error(rid, code, message, data=None):
    err = {"code": code, "message": message}
    if data is not None:
        err["data"] = data
    out = {"jsonrpc": "2.0", "error": err}
    if rid is not None:
        out["id"] = rid
    return out


def serve(server, lines, out):
    for line in lines:
        if not line.strip():
            continue
        try:
            msg = json.loads(line)
        except ValueError:
            reply = _error(None, -32700, "Parse error")
        else:
            reply = server.handle(msg)
        if reply is not None:
            out.write(json.dumps(reply, ensure_ascii=False, separators=(",", ":")) + "\n")   # json escapes newlines: one line
            out.flush()


def main():
    ap = argparse.ArgumentParser(description="MCP server (stdio) for the agent observer")
    ap.add_argument("mode", choices=["demo", "jdbc"])
    ap.add_argument("--admin", action="store_true", help="every user of the roster; without it, only RAMF_USER_ID")
    opt = ap.parse_args()
    protocol = sys.stdout
    sys.stdout = sys.stderr         # nothing but protocol messages may reach standard output
    scope = insight.open_scope(opt.mode, opt.admin)
    print("rapidsagent-observer MCP server ready (" + ("all users" if scope.user is None else "user " + scope.user) + ")", file=sys.stderr, flush=True)
    serve(Server(scope), sys.stdin, protocol)


if __name__ == "__main__":
    main()

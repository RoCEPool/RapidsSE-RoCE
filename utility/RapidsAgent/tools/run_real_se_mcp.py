#!/usr/bin/env python3
"""The model interfaces against a real native RapidsSE node: tools, MCP server, model bridge.

Needs RAPIDS_JDBC_URL (jdbc:se://host:port), RAPIDS_JDBC_USER, RAPIDS_JDBC_PASSWORD and
RAPIDS_SE_SPOOL_DIR (plus RAPIDS_SE_SPOOL_SERVER_DIR when the node mounts it elsewhere).
--reset-table drops and recreates am_outbox_event: use a database kept for testing.
The model is a scripted stand-in on localhost (no key, nothing leaves the machine); with
--live qwen|deepseek the same question is also put to the real provider (needs its API key).
Writes results/mcp/real-se.json and exits non-zero when a check fails.
"""
import argparse, json, os, subprocess, sys, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from agent_memory import ask, insight
from agent_memory.observer import jdbc, check_write_path
from agent_memory.se_events import writer_for, flush_events
from agent_memory.run_tags import observe_run
from agent_memory.service import IdentityScope
from tests.test_ask import Fake, calls, says

META = {"io.modelcontextprotocol/protocolVersion": "2026-07-28", "io.modelcontextprotocol/clientCapabilities": {}}


def mcp(messages, user=None):
    env = dict(os.environ, RAMF_TENANT_ID="lab")
    env.pop("RAMF_USER_ID", None)
    if user:
        env["RAMF_USER_ID"] = user
    p = subprocess.run([sys.executable, "-m", "agent_memory.mcp", "jdbc"] + ([] if user else ["--admin"]),
                       input="".join(json.dumps(m) + "\n" for m in messages), capture_output=True, text=True, cwd=ROOT, env=env, timeout=120)
    if p.returncode:
        raise RuntimeError(p.stderr[-500:])
    return [json.loads(line) for line in p.stdout.splitlines()]


def text(reply):
    return json.loads(reply["result"]["content"][0]["text"])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--reset-table", action="store_true")
    ap.add_argument("--live", choices=["qwen", "deepseek"])
    opt = ap.parse_args()
    for k in ("RAMF_TENANT_ID", "RAMF_USER_ID", "RAMF_AGENT_ID", "RAMF_MEMORY_ID"):
        os.environ.pop(k, None)
    roster = json.loads((ROOT / "fleet.json").read_text())
    users = sorted(roster)[:3]
    out, checks = {}, []

    def check(name, ok, detail=""):
        checks.append(dict(check=name, ok=bool(ok), detail=str(detail)[:400]))
        print(("PASS " if ok else "FAIL ") + name + (" - " + str(detail)[:300] if detail else ""), flush=True)

    with jdbc() as db:
        if opt.reset_table:
            try: db.execute("DROP TABLE am_outbox_event")
            except Exception: pass
            db.execute((ROOT / "sql/003_se_observer.sql").read_text())
        check("node reads the spool directory", check_write_path(db))
        writer = writer_for(db)
        stamp = time.strftime("%H%M%S")
        failing = (users[1], roster[users[1]][0])
        for u in users:
            for a in roster[u]:
                try:
                    with observe_run(writer, IdentityScope("lab", u, a, "dev"), run_id=f"M-{stamp}-{u}-{a}", namespace="ns-" + u, pod=(u + "-" + a).lower(), uid="pod-" + u + a):
                        if (u, a) == failing:
                            raise ArithmeticError()
                except ArithmeticError:
                    pass
        flush_events(db)
        n = sum(len(roster[u]) for u in users)

        # 1. the tools, in this process
        scope = insight.Scope(db, "lab", None, roster)
        t = time.monotonic(); o = json.loads(insight.call(scope, "fleet_overview", {})); first_ms = (time.monotonic() - t) * 1000
        check("overview counts the runs just written", o["runs"]["failed"] >= 1 and o["runs"]["succeeded"] >= n - 1 and o["agents"] == 250, o)
        f = json.loads(insight.call(scope, "failed_runs", {"user": failing[0]}))
        mine = [r for r in f["runs"] if r["run"] == f"M-{stamp}-{failing[0]}-{failing[1]}"]
        check("the failed run is found with its pod and namespace", len(mine) == 1 and mine[0]["pod"] == (failing[0] + "-" + failing[1]).lower() and mine[0]["namespace"] == "ns-" + failing[0], mine)
        e = json.loads(insight.call(scope, "agent_events", {"user": users[0], "agent": roster[users[0]][0], "limit": 2}))
        check("an agent's latest events come back newest first", [x["event"] for x in e["events"]] == ["RUN_SUCCEEDED", "RUN_STARTED"], e["events"])
        out["tool_first_call_ms"] = round(first_ms, 1)

        # 2. the model bridge over the same connection, with a scripted model
        fake = Fake([calls(("fleet_overview", "{}"), ("failed_runs", json.dumps({"user": failing[0]}))), says("done")])
        try:
            r = ask.ask(ask.Model("local", base=fake.base, model="scripted"), scope, "Which agents failed?")
            sent = [m for m in fake.seen[1][1]["messages"] if m["role"] == "tool"]
            check("model bridge: tool results from RapidsSE reach the model", r["answer"] == "done" and all(c["ok"] for c in r["calls"]) and f"M-{stamp}-{failing[0]}-{failing[1]}" in sent[1]["content"], r["calls"])
            one = insight.Scope(db, "lab", users[2], roster)
            fake.replies[:] = [calls(("failed_runs", json.dumps({"user": failing[0]}))), says("refused")]
            r = ask.ask(ask.Model("local", base=fake.base, model="scripted"), one, "Show another user's failures")
            leaked = [m["content"] for m in fake.seen[-1][1]["messages"] if m["role"] == "tool"]
            check("model bridge: a user scope gives the model nothing of another user", r["calls"][0]["ok"] is False and failing[0] not in json.dumps(leaked), leaked)
        finally:
            fake.close()
        if opt.live:
            try:
                t = time.monotonic()
                r = ask.ask(ask.Model(opt.live), scope, "Which agent runs failed in the last 5 minutes? Give the user, agent and pod.")
                check("live " + opt.live + ": answered from tool data", any(c["ok"] for c in r["calls"]) and failing[1] in r["answer"], dict(seconds=round(time.monotonic() - t, 1), calls=r["calls"], usage=r["usage"], answer=r["answer"][:300]))
            except ask.ModelError as x:
                check("live " + opt.live + ": answered from tool data", False, x)

    # 3. the MCP server as a client would start it, reading RapidsSE itself
    t = time.monotonic()
    got = mcp([dict(jsonrpc="2.0", id=1, method="server/discover", params={"_meta": META}),
               dict(jsonrpc="2.0", id=2, method="tools/list", params={"_meta": META}),
               dict(jsonrpc="2.0", id=3, method="tools/call", params=dict(name="list_agents", arguments={"state": "failed"}, _meta=META))])
    out["mcp_process_seconds"] = round(time.monotonic() - t, 2)
    failed = text(got[2])["agents"]
    check("MCP (2026-07-28, admin): discover, list, call against RapidsSE", got[0]["result"]["supportedVersions"] == ["2026-07-28"] and len(got[1]["result"]["tools"]) == 6
          and any((a["user"], a["agent"]) == failing for a in failed), failed[:3])
    got = mcp([dict(jsonrpc="2.0", id=1, method="initialize", params=dict(protocolVersion="2025-06-18", capabilities={}, clientInfo=dict(name="acceptance", version="1"))),
               dict(jsonrpc="2.0", method="notifications/initialized"),
               dict(jsonrpc="2.0", id=2, method="tools/call", params=dict(name="list_agents", arguments={})),
               dict(jsonrpc="2.0", id=3, method="tools/call", params=dict(name="failed_runs", arguments={"user": failing[0]}))], user=users[2])
    own = text(got[1])
    check("MCP (2025-06-18 handshake, one user): sees only that user", got[0]["result"]["protocolVersion"] == "2025-06-18" and {a["user"] for a in own["agents"]} == {users[2]}
          and own["total"] == len(roster[users[2]]) and got[2]["result"]["isError"] is True, got[2]["result"]["content"][0]["text"])

    out["checks"] = checks
    out["passed"] = all(c["ok"] for c in checks)
    path = ROOT / "results/mcp/real-se.json"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(out, ensure_ascii=False, indent=1) + "\n")
    print(("ALL PASS" if out["passed"] else "FAILED") + " -> " + str(path.relative_to(ROOT)))
    sys.exit(0 if out["passed"] else 1)


if __name__ == "__main__":
    main()

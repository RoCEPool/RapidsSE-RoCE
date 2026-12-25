#!/usr/bin/env python3
"""The model gateway against a real native RapidsSE node.

Needs RAPIDS_JDBC_URL (jdbc:se://host:port), RAPIDS_JDBC_USER, RAPIDS_JDBC_PASSWORD and
RAPIDS_SE_SPOOL_DIR (plus RAPIDS_SE_SPOOL_SERVER_DIR when the node mounts it elsewhere).
--reset-table drops and recreates am_outbox_event: use a database kept for testing.
The provider is a stand-in on localhost that answers the OpenAI way (no key, nothing leaves the
machine). With --live qwen|deepseek one real call, plain and streamed, also goes through the
gateway to the provider (needs its API key) and its recorded token counts are checked against
the provider's own reply.
Writes results/llm/real-se.json and exits non-zero when a check fails.
"""
import argparse, http.client, json, os, statistics, sys, threading, time
from pathlib import Path
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from agent_memory import insight, llm_gateway
from agent_memory.ask import PROVIDERS
from agent_memory.observer import jdbc, check_write_path
from agent_memory.se_events import writer_for, flush_events
from tests.test_llm_gateway import Provider

AGENTS, CALLS = 5, 40           # one user's five agents, 40 calls each, every other call streamed


def call(port, path, body, headers=None, conn=None):
    c = conn or http.client.HTTPConnection("127.0.0.1", port, timeout=120)
    c.request("POST", path, json.dumps(body).encode(), dict({"Content-Type": "application/json"}, **(headers or {})))
    r = c.getresponse()
    data = r.read()
    if conn is None:
        c.close()
    return r.status, data


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--reset-table", action="store_true")
    ap.add_argument("--live", choices=["qwen", "deepseek"])
    opt = ap.parse_args()
    for k in ("RAMF_TENANT_ID", "RAMF_USER_ID", "RAMF_AGENT_ID", "RAMF_MEMORY_ID"):
        os.environ.pop(k, None)
    roster = json.loads((ROOT / "fleet.json").read_text())
    user = sorted(roster)[0]
    agents = roster[user][:AGENTS]
    out, checks = {}, []

    def check(name, ok, detail=""):
        checks.append(dict(check=name, ok=bool(ok), detail=str(detail)[:500]))
        print(("PASS " if ok else "FAIL ") + name + (" - " + str(detail)[:300] if detail else ""), flush=True)

    fake = Provider()
    with jdbc() as db:
        if opt.reset_table:
            try: db.execute("DROP TABLE am_outbox_event")
            except Exception: pass
            db.execute((ROOT / "sql/003_se_observer.sql").read_text())
        check("node reads the spool directory", check_write_path(db))
        writer = writer_for(db)
        providers = {"qwen": llm_gateway.Upstream("qwen", fake.base, ""), "deepseek": llm_gateway.Upstream("deepseek", fake.base, "")}
        gw = llm_gateway.Gateway(writer, "lab", user, "dev", None, roster[user], dict(pod=user.lower() + "-pod", namespace="ns-" + user.lower(), uid="uid-1"), providers)
        server = llm_gateway.serve(gw, "127.0.0.1", 0)
        port = server.server_address[1]
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            # 1. five agents call at once; every other call is streamed
            errors = []
            def work(agent):
                conn = http.client.HTTPConnection("127.0.0.1", port, timeout=60)
                for i in range(CALLS):
                    stream = i % 2 == 1
                    try:
                        s, data = call(port, "/qwen/v1/chat/completions" if stream else "/deepseek/v1/chat/completions",
                                       {"model": "qwen-plus" if stream else "deepseek-flash", "stream": stream, "messages": [{"role": "user", "content": "hello"}]},
                                       {"x-ramf-agent": agent, "x-ramf-run-id": f"L-{agent}-{i // 10}"}, conn)
                        if s != 200 or (b"[DONE]" not in data if stream else json.loads(data)["usage"]["total_tokens"] != 60):
                            errors.append((agent, i, s))
                    except Exception as e:
                        errors.append((agent, i, repr(e)))
                conn.close()
            threads = [threading.Thread(target=work, args=(a,)) for a in agents]
            t0 = time.monotonic()
            for t in threads: t.start()
            for t in threads: t.join()
            took = time.monotonic() - t0
            flush_events(db)
            n = AGENTS * CALLS
            check("every call got its answer through the gateway", not errors, errors[:3] or f"{n} calls in {took:.2f} s")
            check("every call was recorded", gw.stats == dict(calls=n, recorded=n, not_recorded=0) and writer.stats["lost"] == 0, dict(gw.stats, statements=writer.stats["batches"]))

            # 2. what RapidsSE now says about them
            scope = insight.Scope(db, "lab", None, roster)
            t = time.monotonic(); u = json.loads(insight.call(scope, "model_usage", {})); query_ms = (time.monotonic() - t) * 1000
            tot = u["totals"]
            want = dict(calls=n, failed=0, prompt_tokens=n // 2 * (50 + 120), completion_tokens=n // 2 * (10 + 30), total_tokens=n // 2 * (60 + 150),
                        cached_tokens=n // 2 * (40 + 100), reasoning_tokens=n // 2 * 7, calls_without_token_counts=0)
            check("token totals read back from RapidsSE are exact", {k: tot[k] for k in want} == want, {k: tot[k] for k in want})
            check("per model and per agent", sorted((m["provider"], m["calls"], m["total_tokens"]) for m in u["by_model"]) == [("deepseek", n // 2, n // 2 * 60), ("qwen", n // 2, n // 2 * 150)]
                  and sorted((a["agent"], a["calls"]) for a in u["by_agent"]) == sorted((a, CALLS) for a in agents), [(m["model"], m["calls"]) for m in u["by_model"]])
            check("latency and time to first byte are present", tot["latency"]["median_ms"] > 0 and tot["first_byte"]["median_ms"] > 0 and u["slowest"][0]["pod"] == user.lower() + "-pod", tot["latency"])
            other = json.loads(insight.call(insight.Scope(db, "lab", sorted(roster)[1], roster), "model_usage", {}))
            check("another user sees none of it", other["totals"]["calls"] == 0)
            check("run views are unchanged by model calls", json.loads(insight.call(scope, "fleet_overview", {}))["events"] == 0)

            # 3. what the gateway adds to a call, on one kept-alive connection each
            def median_ms(host_port, path, extra):
                c = http.client.HTTPConnection("127.0.0.1", host_port, timeout=60)
                c.connect(); c.sock.setsockopt(6, 1, 1)          # TCP_NODELAY, as the SDKs' HTTP clients set it
                ms = []
                for _ in range(300):
                    t = time.perf_counter(); call(host_port, path, {"model": "m", "messages": []}, extra, c); ms.append((time.perf_counter() - t) * 1000)
                c.close()
                return statistics.median(ms[50:])
            direct = median_ms(urlsplit(fake.base).port, "/compat/v1/chat/completions", {})
            through = median_ms(port, "/deepseek/v1/chat/completions", {"x-ramf-agent": agents[0]})
            flush_events(db)
            out["overhead"] = dict(direct_ms_median=round(direct, 3), through_gateway_ms_median=round(through, 3), added_ms=round(through - direct, 3))
            check("the gateway adds little to a call", through - direct < 10, out["overhead"])
            out.update(calls=n, seconds=round(took, 2), usage_query_ms=round(query_ms, 1), statements=writer.stats["batches"])

            if opt.live:
                p = PROVIDERS[opt.live]
                base = os.getenv("RAMF_LLM_UPSTREAM_" + opt.live.upper()) or p["base"]
                key = os.getenv(p["key"], "")
                gw.providers[opt.live] = llm_gateway.Upstream(opt.live, base, key)
                model = os.getenv("RAMF_LLM_MODEL") or p["model"]
                before = gw.stats["calls"]
                s1, plain = call(port, f"/{opt.live}/v1/chat/completions", {"model": model, "messages": [{"role": "user", "content": "Answer with one word: OK"}]}, {"x-ramf-agent": agents[0], "x-ramf-run-id": "LIVE"})
                s2, sse = call(port, f"/{opt.live}/v1/chat/completions", {"model": model, "stream": True, "messages": [{"role": "user", "content": "Answer with one word: OK"}]}, {"x-ramf-agent": agents[0], "x-ramf-run-id": "LIVE"})
                flush_events(db)
                rows = [json.loads(r[0]) for r in db.query("SELECT payload_json FROM am_outbox_event WHERE tenant_id=? AND aggregate_id=? ORDER BY created_at_ns", ("lab", "LIVE"))]
                usage = json.loads(plain).get("usage", {}) if s1 == 200 else {}
                detail = dict(status=(s1, s2), provider_usage=usage, recorded=[{k: r.get(k) for k in ("model", "stream", "status", "prompt_tokens", "completion_tokens", "total_tokens", "latency_ms", "first_byte_ms")} for r in rows])
                check("live " + opt.live + ": plain call recorded with the provider's own token counts", s1 == 200 and len(rows) == 2 and rows[0].get("total_tokens") == usage.get("total_tokens") and usage.get("total_tokens", 0) > 0, detail)
                check("live " + opt.live + ": streamed call recorded with token counts, stream ends with [DONE]", s2 == 200 and b"[DONE]" in sse and len(rows) == 2 and rows[1].get("total_tokens", 0) > 0 and gw.stats["calls"] == before + 2, detail["recorded"][1:] or sse[:200])
        finally:
            server.shutdown(); server.server_close(); fake.close()

    out["checks"] = checks
    out["passed"] = all(c["ok"] for c in checks)
    path = ROOT / "results/llm/real-se.json"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(out, ensure_ascii=False, indent=1) + "\n")
    print(("ALL PASS" if out["passed"] else "FAILED") + " -> " + str(path.relative_to(ROOT)))
    sys.exit(0 if out["passed"] else 1)


if __name__ == "__main__":
    main()

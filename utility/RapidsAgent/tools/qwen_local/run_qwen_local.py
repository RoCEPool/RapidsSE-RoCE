#!/usr/bin/env python3
"""Real-model test of the model gateway: a local Qwen, five agents, every call checked.

    python3 tools/qwen_local/run_qwen_local.py --work DIR        run the test
    python3 tools/qwen_local/run_qwen_local.py --load CALLS.db   put recorded calls into RapidsSE

The first form needs Linux x86-64 and Python 3.10+; no GPU. It
  1. gets llama.cpp (pinned release, SHA256 checked) and the official Qwen3-0.6B GGUF (SHA256
     checked) into DIR unless they are there; --model names a file fetched another way,
  2. starts llama-server and the gateway (agent_memory.llm_gateway) on localhost,
  3. lets 5 agents of one user make 12 calls each at the same time: half streamed, half of the
     streamed ones without asking for token counts, two of the 60 malformed on purpose,
  4. compares every recorded call with what the model itself returned to the agent.
When RAPIDS_JDBC_URL is set the gateway writes to RapidsSE while the test runs; otherwise it
writes DIR/calls.db, which --load copies into RapidsSE later (RAPIDS_JDBC_URL, _USER, _PASSWORD
and RAPIDS_SE_SPOOL_DIR; --reset-table recreates am_outbox_event: use a test database).
Results: DIR/qwen-local.json, or results/llm/qwen-local-rapidsse.json for --load.
Exits non-zero when a check fails.
"""
import argparse, hashlib, http.client, json, os, signal, sqlite3, subprocess, sys, tarfile, threading, time, urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

LLAMA = ("https://github.com/ggml-org/llama.cpp/releases/download/b13642/llama-b13642-bin-ubuntu-x64.tar.gz",
         "2facaca94bc20f10f734bfdc1d27b031cb1f9b1f7d07b996392d109edcd4e36a")
MODEL = "Qwen3-0.6B-Q8_0.gguf"
MODEL_SHA = "9465e63a22add5354d9bb4b99e90117043c7124007664907259bd16d043bb031"
MODEL_URLS = ["https://www.modelscope.cn/models/Qwen/Qwen3-0.6B-GGUF/resolve/master/" + MODEL,
              "https://huggingface.co/Qwen/Qwen3-0.6B-GGUF/resolve/main/" + MODEL]
USER, AGENTS, CALLS = "U01", ["Plan", "Search", "Code", "Review", "Test"], 12
MALFORMED = {("Review", 2), ("Test", 3)}
PROMPTS = ["Explain RDMA in one sentence.", "Name three common database index structures.", "Write a Python one-liner that reverses a string.",
           "Rewrite this sentence in the passive voice: a memory pool speeds up model inference.",
           "What is a Kubernetes pod? Answer in two sentences.", "Give the average time complexity of quicksort and say why."]
TOKENS = ("prompt_tokens", "completion_tokens", "total_tokens")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def fetch(urls, path, digest):
    if path.is_file() and sha256(path) == digest:
        return path
    for url in urls:
        try:
            print("downloading " + url, flush=True)
            part = path.with_suffix(".part")
            with urllib.request.urlopen(url, timeout=60) as r, open(part, "wb") as f:
                while block := r.read(1 << 20):
                    f.write(block)
            if sha256(part) == digest:
                part.rename(path)
                return path
            print("  refused: SHA256 differs from the pinned one", flush=True)
            part.unlink()
        except OSError as e:
            print("  failed: " + str(e), flush=True)
    sys.exit("Cannot get " + path.name + ". Fetch it on another machine (Windows: get_qwen.bat) and pass it with --model.")


def wait_http(port, path, seconds, process):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if process.poll() is not None:
            sys.exit("A server ended early; see its log in the work directory")
        try:
            c = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
            c.request("GET", path)
            if c.getresponse().status == 200:
                return
        except OSError:
            pass
        time.sleep(.5)
    sys.exit("No server on port %d after %d s" % (port, seconds))


def one_call(port, agent, i, run):
    stream = i % 2 == 1
    asks = stream and i % 4 == 1
    malformed = (agent, i) in MALFORMED
    body = {"model": "qwen3-0.6b", "stream": stream, "max_tokens": 56 + 16 * (i % 3),
            "messages": [{"role": "system", "content": "You are a concise assistant." + (" /no_think" if i % 3 else "")},
                         {"role": "user", "content": PROMPTS[(i + len(agent)) % len(PROMPTS)]}]}
    if asks:
        body["stream_options"] = {"include_usage": True}
    if malformed:
        body = {"model": "qwen3-0.6b", "messages": "not a list"}
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=600)
    t = time.monotonic()
    c.request("POST", "/local/v1/chat/completions", json.dumps(body).encode(),
              {"Content-Type": "application/json", "x-ramf-agent": agent, "x-ramf-run-id": run})
    r = c.getresponse()
    data = r.read()
    c.close()
    rec = dict(run=run, agent=agent, stream=stream, asked_for_usage=asks, malformed=malformed, status=r.status, seconds=round(time.monotonic() - t, 2))
    if r.status == 200 and stream:
        lines = [l[5:].strip() for l in data.decode().split("\n") if l.startswith("data:")]
        chunks = [json.loads(l) for l in lines if l != "[DONE]"]
        rec.update(done="[DONE]" in lines, usage_chunks=sum(1 for x in chunks if x.get("usage") and x.get("choices") == []),
                   usage=next((x["usage"] for x in reversed(chunks) if x.get("usage")), None))
    elif r.status == 200:
        rec["usage"] = json.loads(data).get("usage")
    return rec


def compare(calls, recorded):
    """@return (counts by kind, mismatches): each call the agents made against its recorded event."""
    kinds, wrong = dict(plain=0, stream_asked=0, stream_not_asked=0, malformed=0), []
    for r in calls:
        agent, p = recorded.get(r["run"], (None, {}))
        if agent != r["agent"]:
            wrong.append([r["run"], "not recorded for its agent"])
            continue
        u = r.get("usage") or {}
        same = all(p.get(k) == u.get(k) and type(u.get(k)) is int for k in TOKENS)
        if r["malformed"]:
            kind, ok = "malformed", p.get("ok") is False and p.get("status") == r["status"] >= 400
        elif not r["stream"]:
            kind, ok = "plain", same
        elif r["asked_for_usage"]:
            kind, ok = "stream_asked", same and r["usage_chunks"] == 1 and r["done"]
        else:       # the gateway asked in the agent's place: counts recorded, the extra chunk not passed on
            kind, ok = "stream_not_asked", (p.get("total_tokens") or 0) > 0 and r["usage_chunks"] == 0 and r["done"]
        kinds[kind] += 1
        if not ok:
            wrong.append([r["run"], kind])
    return kinds, wrong


def test(opt):
    work = Path(opt.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    archive = fetch([LLAMA[0]], work / "llama.tar.gz", LLAMA[1])
    if not list(work.glob("llama-*/llama-server")):
        with tarfile.open(archive) as t:
            t.extractall(work)
    server = next(work.glob("llama-*/llama-server"))
    model = Path(opt.model) if opt.model else fetch(MODEL_URLS, work / MODEL, MODEL_SHA)
    if sha256(model) != MODEL_SHA:
        sys.exit(str(model) + " is not the official " + MODEL)
    live = bool(os.getenv("RAPIDS_JDBC_URL"))
    stamp = time.strftime("%H%M%S")
    env = dict(os.environ, RAMF_TENANT_ID="lab", RAMF_USER_ID=USER, RAMF_MEMORY_ID="dev", POD_NAME="qwen-local", POD_NAMESPACE="local", POD_UID="local-1",
               RAMF_LLM_BASE_URL="http://127.0.0.1:%d/v1" % opt.model_port, RAMF_LLM_SQLITE=str(work / "calls.db"))
    env.pop("RAMF_AGENT_ID", None)
    if not live:
        for f in work.glob("calls.db*"):
            f.unlink()
    procs = []
    try:
        with open(work / "llama.log", "w") as log:
            procs.append(subprocess.Popen([str(server), "-m", str(model), "--host", "127.0.0.1", "--port", str(opt.model_port), "-c", "8192", "-np", "2",
                                           "--alias", "qwen3-0.6b"], stdout=log, stderr=log, env=dict(os.environ, LD_LIBRARY_PATH=str(server.parent))))
        wait_http(opt.model_port, "/health", 120, procs[0])
        with open(work / "gateway.log", "w") as log:
            procs.append(subprocess.Popen([sys.executable, "-m", "agent_memory.llm_gateway", "jdbc" if live else "sqlite", "--port", str(opt.port)],
                                          stdout=log, stderr=log, env=env, cwd=ROOT))
        wait_http(opt.port, "/healthz", 60, procs[1])
        calls, errors, lock = [], [], threading.Lock()

        def agent_loop(agent):
            for i in range(CALLS):
                try:
                    rec = one_call(opt.port, agent, i, "Q%s-%s-%d" % (stamp, agent, i))
                    with lock:
                        calls.append(rec)
                except Exception as e:
                    with lock:
                        errors.append([agent, i, repr(e)])
        threads = [threading.Thread(target=agent_loop, args=(a,)) for a in AGENTS]
        t = time.monotonic()
        for x in threads: x.start()
        for x in threads: x.join()
        seconds = round(time.monotonic() - t, 1)
    finally:
        for p in reversed(procs):       # the gateway first: SIGTERM makes it write what is queued
            p.send_signal(signal.SIGTERM)
            try: p.wait(30)
            except subprocess.TimeoutExpired: p.kill()
    if live:
        from agent_memory.observer import jdbc
        with jdbc() as db:
            rows = db.query("SELECT agent_id,payload_json FROM am_outbox_event WHERE tenant_id=? AND user_id=? AND event_type=? AND created_at_ns>=?",
                            ("lab", USER, "LLM_CALL", time.time_ns() - 3600 * 10**9))
    else:
        rows = sqlite3.connect(work / "calls.db").execute("SELECT agent_id,payload_json FROM am_outbox_event WHERE event_type='LLM_CALL'").fetchall()
    recorded = {}
    for agent, payload in rows:
        p = json.loads(payload)
        if p["_ramf_run"]["run"].startswith("Q%s-" % stamp):
            recorded[p["_ramf_run"]["run"]] = (agent, p)
    kinds, wrong = compare(calls, recorded)
    n = len(AGENTS) * CALLS
    out = dict(model=MODEL, model_sha256=MODEL_SHA, llama_cpp="b13642", cpus=os.cpu_count(), written_to="RapidsSE" if live else "calls.db", seconds=seconds,
               calls=len(calls), recorded=len(recorded), kinds=kinds, mismatches=wrong, errors=errors,
               total_tokens=sum(p.get("total_tokens", 0) for _, p in recorded.values()),
               passed=len(calls) == len(recorded) == n and not wrong and not errors, agent_side=calls)
    (work / "qwen-local.json").write_text(json.dumps(out, indent=1) + "\n")
    print(json.dumps({k: v for k, v in out.items() if k != "agent_side"}, indent=1))
    return out["passed"]


def load(opt):
    from agent_memory import insight
    from agent_memory.observer import jdbc
    cols = "event_id,tenant_id,user_id,agent_id,memory_space_id,aggregate_type,aggregate_id,event_type,payload_json,status,created_at_ns"
    rows = sqlite3.connect(opt.load).execute("SELECT " + cols + " FROM am_outbox_event WHERE event_type='LLM_CALL' ORDER BY created_at_ns").fetchall()
    if not rows:
        sys.exit("No recorded calls in " + opt.load)
    minutes = int((time.time_ns() - rows[0][10]) // 60_000_000_000) + 2
    if minutes > 1440:
        sys.exit("The calls are older than a day; the usage query cannot reach them")
    roster = json.loads((ROOT / "fleet.json").read_text())
    with jdbc() as db:
        if opt.reset_table:
            try: db.execute("DROP TABLE am_outbox_event")
            except Exception: pass
            db.execute((ROOT / "sql/003_se_observer.sql").read_text())
        n = db.execute("INSERT INTO am_outbox_event (" + cols + ") VALUES " + ",".join(["(?,?,?,?,?,?,?,?,?,?,?)"] * len(rows)), tuple(v for r in rows for v in r))
        ids = {r[0]: r[8] for r in rows}
        back = {r[0]: r[1] for r in db.query("SELECT event_id,payload_json FROM am_outbox_event WHERE tenant_id=? AND event_type=?", (rows[0][1], "LLM_CALL"))}
        usage = json.loads(insight.call(insight.Scope(db, rows[0][1], None, roster), "model_usage", {"minutes": minutes}))
    usage.pop("per_minute")
    want = sum(json.loads(r[8]).get("total_tokens", 0) for r in rows)
    out = dict(rows=len(rows), loaded=n, read_back_identical=all(back.get(k) == v for k, v in ids.items()), total_tokens=want, usage_from_rapidsse=usage)
    out["passed"] = n == len(rows) and out["read_back_identical"] and (not opt.reset_table or usage["totals"]["total_tokens"] == want)
    path = ROOT / "results/llm/qwen-local-rapidsse.json"
    path.write_text(json.dumps(out, indent=1) + "\n")
    print(json.dumps({**{k: v for k, v in out.items() if k != "usage_from_rapidsse"}, "totals": usage["totals"]}, indent=1))
    return out["passed"]


def main():
    ap = argparse.ArgumentParser(description="Real-model test of the model gateway with a local Qwen")
    ap.add_argument("--work", help="directory for llama.cpp, the model and the results")
    ap.add_argument("--model", help="an already downloaded " + MODEL)
    ap.add_argument("--port", type=int, default=8793)
    ap.add_argument("--model-port", type=int, default=8080)
    ap.add_argument("--load", metavar="CALLS.db")
    ap.add_argument("--reset-table", action="store_true")
    opt = ap.parse_args()
    if bool(opt.work) == bool(opt.load):
        ap.error("give --work DIR or --load CALLS.db")
    sys.exit(0 if (load(opt) if opt.load else test(opt)) else 1)


if __name__ == "__main__":
    main()

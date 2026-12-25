#!/usr/bin/env python3
"""50 users x 5 agents against a real native RapidsSE node, through the shipped code paths.

Needs RAPIDS_JDBC_URL (jdbc:se://host:port), RAPIDS_JDBC_USER, RAPIDS_JDBC_PASSWORD and
RAPIDS_SE_SPOOL_DIR (plus RAPIDS_SE_SPOOL_SERVER_DIR when the node mounts it elsewhere).
--reset-table drops and recreates am_outbox_event: use a database kept for testing.
Writes results/fleet/real-se.json and exits non-zero when a check fails.
"""
import argparse, json, os, statistics, sys, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from agent_memory.observer import jdbc, recent, check_write_path
from agent_memory.se_events import writer_for, flush_events
from agent_memory.run_tags import observe_run
from agent_memory.service import IdentityScope
from agent_memory.errors import IsolationViolation
from agent_memory import fleet


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--reset-table", action="store_true")
    ap.add_argument("--sustain-seconds", type=int, default=30)
    opt = ap.parse_args()
    for k in ("RAMF_TENANT_ID", "RAMF_USER_ID", "RAMF_AGENT_ID", "RAMF_MEMORY_ID"):
        os.environ.pop(k, None)
    roster = json.loads((ROOT / "fleet.json").read_text())
    ids = [(u, a) for u, agents in roster.items() for a in agents]
    out, checks = dict(agents=len(ids), users=len(roster)), []

    def check(name, ok, detail=""):
        checks.append(dict(check=name, ok=bool(ok), detail=str(detail)))
        print(("PASS " if ok else "FAIL ") + name + (" - " + str(detail) if detail else ""), flush=True)

    with jdbc() as db:
        if opt.reset_table:
            try: db.execute("DROP TABLE am_outbox_event")
            except Exception: pass
            db.execute((ROOT / "sql/003_se_observer.sql").read_text())
        check("node reads the spool directory", check_write_path(db))
        writer = writer_for(db)
        check("JDBC session uses the batched writer", writer.batch_ms > 0, f"{writer.batch_ms} ms")

        # 1. all 250 agents run one task at the same moment
        barrier = threading.Barrier(len(ids), timeout=60)
        overhead = []
        def once(i, u, a):
            barrier.wait()
            t = time.monotonic()
            with observe_run(writer, IdentityScope("lab", u, a, "dev"), run_id=f"R-{i:03}-burst", namespace="ns-" + u, pod=u + "-" + a, uid=f"pod-{i:03}"):
                pass
            overhead.append((time.monotonic() - t) * 1000)
        threads = [threading.Thread(target=once, args=(i, u, a)) for i, (u, a) in enumerate(ids)]
        t0 = time.monotonic()
        for t in threads: t.start()
        for t in threads: t.join()
        tasks_done = time.monotonic() - t0
        flush_events(db)
        burst = time.monotonic() - t0
        out["burst"] = dict(events=2 * len(ids), tasks_done_seconds=round(tasks_done, 3), all_written_seconds=round(burst, 3),
                            events_per_second=round(2 * len(ids) / burst), task_overhead_ms_median=round(statistics.median(overhead), 3),
                            task_overhead_ms_max=round(max(overhead), 3), statements=writer.stats["batches"])
        check("burst: 500 events written", writer.stats["events"] == 2 * len(ids) and writer.stats["lost"] == 0, out["burst"])

        # 2. the dashboard queries
        now = time.time_ns()
        t = time.monotonic(); admin = fleet.read(db, "lab", None, roster, now); admin_s = time.monotonic() - t
        check("admin view sees every agent", len(admin["events"]) == 500 and len({(r[1], r[2]) for r in admin["events"]}) == 250 and not admin["partial"],
              f"{len(admin['events'])} events, {admin['queries']} query, {admin_s:.2f} s")
        times, bad = [], []
        for u in roster:
            t = time.monotonic(); mine = fleet.read(db, "lab", u, roster, time.time_ns()); times.append(time.monotonic() - t)
            if {r[1] for r in mine["events"]} != {u} or len(mine["events"]) != 10 or set(mine["roster"]) != {u}: bad.append(u)
        check("each of the 50 users sees only its own 5 agents", not bad, f"median {statistics.median(times):.2f} s, max {max(times):.2f} s per user view")
        check("another tenant sees nothing", fleet.read(db, "other", None, roster, time.time_ns())["events"] == [])
        out["read"] = dict(admin_seconds=round(admin_s, 3), admin_queries=admin["queries"], user_seconds_median=round(statistics.median(times), 3), user_seconds_max=round(max(times), 3))

        # 3. identifiers RapidsSE cannot take never reach it
        refused = 0
        for bad_id in ("it's", "a\\b"):
            try: IdentityScope("lab", bad_id, "Plan", "dev")
            except IsolationViolation: refused += 1
            try: recent(db, "lab", bad_id)
            except ValueError: refused += 1
        check("quote and backslash identifiers are refused", refused == 4)

        # 4. every agent keeps running tasks for a while
        stop, runs, lock = time.monotonic() + opt.sustain_seconds, [0], threading.Lock()
        def loop(i, u, a):
            n = 0
            while time.monotonic() < stop:
                with observe_run(writer, IdentityScope("lab", u, a, "dev"), run_id=f"R-{i:03}-{n}", namespace="ns-" + u, pod=u + "-" + a, uid=f"pod-{i:03}"):
                    time.sleep(0.2)                       # the task itself
                n += 1
            with lock: runs[0] += n
        before, t0 = writer.stats["events"], time.monotonic()
        threads = [threading.Thread(target=loop, args=(i, u, a)) for i, (u, a) in enumerate(ids)]
        for t in threads: t.start()
        polls = []
        while time.monotonic() < stop:                   # the dashboard keeps reading meanwhile
            t = time.monotonic(); view = fleet.read(db, "lab", None, roster, time.time_ns()); polls.append((time.monotonic() - t, len(view["events"]), view["partial"]))
            time.sleep(2)
        for t in threads: t.join()
        flush_events(db)
        seconds = time.monotonic() - t0
        written = writer.stats["events"] - before
        count = int(db.query("SELECT count(*) FROM am_outbox_event")[0][0])
        out["sustained"] = dict(seconds=round(seconds, 1), runs=runs[0], events=written, events_per_second=round(written / seconds),
                                statements=writer.stats["batches"], largest_batch=writer.stats["largest_batch"],
                                dashboard_polls=len(polls), dashboard_seconds_median=round(statistics.median(p[0] for p in polls), 2),
                                dashboard_seconds_max=round(max(p[0] for p in polls), 2), dashboard_events_last=polls[-1][1],
                                dashboard_partial=any(p[2] for p in polls), rows_in_table=count)
        check("sustained: every event is in the table", written == 2 * runs[0] and count == 500 + written and writer.stats["lost"] == 0, out["sustained"])
        check("node still answers", db.query("SELECT count(*) FROM am_outbox_event"))
    out["checks"] = checks
    target = ROOT / "results/fleet/real-se.json"
    target.write_text(json.dumps(out, ensure_ascii=False, indent=2) + "\n")
    print(json.dumps({k: out[k] for k in ("burst", "read", "sustained")}, ensure_ascii=False, indent=1))
    return 0 if all(c["ok"] for c in checks) else 1


if __name__ == "__main__":
    raise SystemExit(main())

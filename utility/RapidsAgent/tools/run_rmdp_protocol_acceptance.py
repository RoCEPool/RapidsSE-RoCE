#!/usr/bin/env python3
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from agent_memory.rmdp import STAGES
from agent_memory.service import AgentMemoryService, IdentityScope
from tests.helpers import make_config, unit_vector


CONTROLS = [
    {
        "control": "Authorisation ticket",
        "before_v0_6": "Context/Request/Scope only compared field by field",
        "before_risk": "Fields can be copied; nothing unforgeable carries the authorisation",
        "after_v0_7": "HMAC-SHA256 closure ticket bound to scope, context, request, mode, deadline and GPU",
        "positive": "A valid ticket runs through the whole chain",
        "negative": "A changed ticket, another user or a replaced context is refused",
    },
    {
        "control": "Sealing of object content",
        "before_v0_6": "ObjectIDs and some checksums verified separately",
        "before_risk": "No single root digest over prompt, memory, vector and KV",
        "after_v0_7": "Sealing receipt with context manifest root, pack SHA-256 and ObjectID",
        "positive": "The pack hash is recomputed on read",
        "negative": "Any change to pack, manifest or ObjectID is refused",
    },
    {
        "control": "Stage order",
        "before_v0_6": "Order of four timestamps checked",
        "before_risk": "Cannot prove that the database and object stages belong to the same closure",
        "after_v0_7": "Ordered 8-stage state machine; a missed performance deadline degrades but does not stop",
        "positive": "Strictly completes DB→Object→Context→SSD→DRAM→HBM→GPU→Close",
        "negative": "Out-of-order stages are refused and no partial delivery chain is written",
    },
    {
        "control": "Continuity of evidence",
        "before_v0_6": "A single consumption receipt with matching values",
        "before_risk": "Stage evidence can be replaced or detached",
        "after_v0_7": "Every stage signed and chained by previous_receipt_hash; the tail hash can be re-verified",
        "positive": "8 signed receipts verifiable in sequence",
        "negative": "A changed previous hash or receipt is refused",
    },
    {
        "control": "One-time delivery / replay protection",
        "before_v0_6": "Delivery jobs could be created repeatedly for one context",
        "before_risk": "Possible repeated delivery to HBM or repeated consumption",
        "after_v0_7": "ClosureID + nonce + one-time JobID/GPU binding",
        "positive": "A single job completes the closure",
        "negative": "A second reservation, a wrong JobID or a wrong GPU is refused",
    },
    {
        "control": "Simulated/real boundary",
        "before_v0_6": "provider_attestation field matched",
        "before_risk": "The run mode was declared outside the signed chain",
        "after_v0_7": "execution.mode written to the ticket and every receipt; separate key domains",
        "positive": "simulation only produces simulated evidence",
        "negative": "A SIM run posing as a REAL attestation is refused",
    },
    {
        "control": "Crash Recovery",
        "before_v0_6": "Database jobs requeued",
        "before_risk": "Possible repeated delivery when the GPU consumed but the database was not updated",
        "after_v0_7": "Persistent keys and an atomic four-stage commit; write-back resumes from GPU_CONSUMED",
        "positive": "key_id and chain verification unchanged after a restart",
        "negative": "A job or scope mismatch during recovery is refused",
    },
    {
        "control": "Final E2E closing gate",
        "before_v0_6": "closed_loop as soon as the consumption receipt fields passed",
        "before_risk": "No proof that the protocol chain itself is complete",
        "after_v0_7": "The signed E2E_CLOSED receipt is written only after the database receipt passed",
        "positive": "Final state E2E_CLOSED, 8/8 stages",
        "negative": "GPU_CONSUMED alone may not be claimed as the final closure",
    },
]


def main() -> int:
    started = time.perf_counter()
    tests = subprocess.run(
        [sys.executable, "-m", "unittest", "tests.test_rmdp_protocol", "-v"],
        cwd=ROOT, capture_output=True, text=True)
    passed = tests.stderr.count(" ... ok")
    live: dict[str, object] = {}
    live_error: str | None = None
    try:
        with tempfile.TemporaryDirectory(prefix="rmdp-acceptance-") as temporary:
            config = make_config(Path(temporary))
            scope = IdentityScope("acceptance", "user-001", "agent-001", "default")
            with AgentMemoryService(str(config)) as service:
                service.create_instance(scope)
                service.put_memory(scope, "RMDP acceptance memory", unit_vector(0), priority=0)
                pack = service.build_context_pack(
                    scope, unit_vector(0), request_id="rmdp-acceptance-request",
                    deadline_ns=time.time_ns() + 10_000_000_000,
                    context_id="rmdp-acceptance-context", prompt="RMDP acceptance prompt",
                    model_id="Qwen3-70B", target_gpu="SIM-GPU-RMDP")
                job = service.enqueue_delivery(scope, pack["context_id"], target_gpu="SIM-GPU-RMDP")
                consumed = service.process_next_delivery()
                closure = service.verify_consumption_closure(
                    scope, pack["context_id"], str(job["job_id"]))
                ledger = json.loads(service.rmdp.ledger_path(pack["rmdp"]["closure_id"]).read_text())
                live = {
                    "execution_mode": "simulation",
                    "acceptance_claim": "SIMULATION_ONLY_NOT_REAL_GPU_EVIDENCE",
                    "closure_id": pack["rmdp"]["closure_id"],
                    "ticket_hash": pack["rmdp"]["ticket_hash"],
                    "key_id": closure["rmdp"]["key_id"],
                    "job_id": job["job_id"],
                    "status": consumed["status"],
                    "final_state": closure["rmdp"]["current_state"],
                    "closed_loop": closure["closed_loop"],
                    "stages": [item["stage"] for item in ledger["receipts"]],
                    "stages_completed": closure["rmdp"]["stages_completed"],
                    "stages_required": closure["rmdp"]["stages_required"],
                    "deadline_met": closure["rmdp"]["deadline_met"],
                }
    except Exception as error:
        live_error = f"{type(error).__name__}: {error}"
    live_ok = (live_error is None and live.get("closed_loop") is True and
               live.get("final_state") == "E2E_CLOSED" and live.get("stages") == list(STAGES))
    expected_cases = 18
    status = ("SIMULATION_ONLY_PASS" if tests.returncode == 0 and
              passed == expected_cases and live_ok else "SIMULATION_FAIL")
    for control in CONTROLS:
        control["result"] = "PASS" if status == "SIMULATION_ONLY_PASS" else "FAIL"
    report = {
        "schema_version": "rapids.rmdp-acceptance/1.0",
        "version": "0.7.1",
        "status": status,
        "protocol_version": "rapids.rmdp/1.0",
        "test_boundary": {
            "protocol_logic": "FUNCTIONALLY_EXECUTED",
            "jdbc": "SQLITE_SIMULATION",
            "ragssd": "RAGSSD_SIMULATION_PROVIDER",
            "gpu": "SIMULATION_PROVIDER",
            "actual_e2e": "NOT_RUN",
        },
        "cases": {"total": expected_cases, "passed": passed,
                  "failed": expected_cases - passed},
        "live_closure": live,
        "live_error": live_error,
        "before_after_controls": CONTROLS,
        "elapsed_seconds": time.perf_counter() - started,
        "test_output_tail": (tests.stdout + tests.stderr)[-3000:],
    }
    output = ROOT / "results/simulation/rmdp_protocol_acceptance.json"
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"status": status, "cases": report["cases"],
                      "final_state": live.get("final_state"), "report": str(output)},
                     ensure_ascii=False, indent=2))
    return 0 if status == "SIMULATION_ONLY_PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())

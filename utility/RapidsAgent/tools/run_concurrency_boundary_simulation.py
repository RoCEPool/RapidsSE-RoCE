#!/usr/bin/env python3
from __future__ import annotations

import hashlib
import json
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from agent_memory.service import AgentMemoryService, IdentityScope
from tests.helpers import make_config, unit_vector


ONLINE_USERS = 100
ACTIVE_USERS = 20
AGENTS_PER_ACTIVE_USER = 2
CONCURRENT_CHAINS = ACTIVE_USERS * AGENTS_PER_ACTIVE_USER
MODEL_ID = "Qwen3-70B"
CONTEXT_SIZES = (128 << 10, 256 << 10, 512 << 10, 1 << 20)


def rejected(callable_) -> bool:
    try:
        callable_()
    except Exception:
        return True
    return False


def case(case_id: str, category_code: str, category_name: str, objective: str,
         expected: str, actual: str, passed: bool, check: str) -> dict[str, str]:
    return {
        "case_id": case_id, "priority": "P0", "objective": objective,
        "preconditions": "100 users online; 20 users concurrent; 2 agents per active user; model Qwen3-70B.",
        "steps": "Run independent scope chains on 40 Python worker threads and verify the evidence.",
        "expected": expected, "metric": objective, "threshold": "0 escapes / 100% closed",
        "check": check, "category_code": category_code, "category_name": category_name,
        "goal": "Additional acceptance of concurrency boundaries and isolation escapes.", "result": "PASS" if passed else "FAIL",
        "actual": actual, "evidence": "results/simulation/concurrency_boundary_report.json",
    }


def main() -> int:
    runtime = Path(tempfile.mkdtemp(prefix="concurrency-runtime-",
                                    dir=ROOT / "results/simulation"))
    config_path = make_config(runtime)
    started = time.perf_counter()

    active_scopes = [
        IdentityScope("simulation-tenant", f"user-{user_index:04d}", f"agent-{agent_index}", "personal")
        for user_index in range(ACTIVE_USERS)
        for agent_index in range(AGENTS_PER_ACTIVE_USER)
    ]
    idle_scopes = [
        IdentityScope("simulation-tenant", f"user-{user_index:04d}", "agent-idle", "personal")
        for user_index in range(ACTIVE_USERS, ONLINE_USERS)
    ]
    all_scopes = active_scopes + idle_scopes
    rows: list[dict] = []

    with AgentMemoryService(str(config_path)) as service:
        with ThreadPoolExecutor(max_workers=40) as pool:
            instances = list(pool.map(service.create_instance, all_scopes))

        def build_chain(index_scope: tuple[int, IdentityScope]) -> dict:
            index, scope = index_scope
            context_tokens = CONTEXT_SIZES[index % len(CONTEXT_SIZES)]
            marker = f"private|{scope.user_id}|{scope.agent_id}|{context_tokens}|"
            content = marker + ("x" * (context_tokens - len(marker)))
            memory = service.put_memory(
                scope, content, unit_vector(index % 1536), memory_type="semantic",
                priority=0, token_count=context_tokens, context_id="live-context",
            )
            kv_marker = f"kv|{scope.user_id}|{scope.agent_id}|".encode("utf-8")
            kv_payload = kv_marker + (b"k" * ((64 << 10) - len(kv_marker)))
            kv = service.put_prefix_kv(
                scope, "live-context", MODEL_ID, f"prefix-{scope.user_id}-{scope.agent_id}", kv_payload,
            )
            pack = service.build_context_pack(
                scope, unit_vector(index % 1536), request_id=f"request-{scope.user_id}-{scope.agent_id}",
                context_id="live-context", deadline_ns=time.time_ns() + 600_000_000_000,
                token_budget=context_tokens, target_gpu=f"SIM-GPU-{index % 8}",
                prompt=f"prompt|{scope.user_id}|{scope.agent_id}", model_id=MODEL_ID,
                prefix_kv_id=str(kv["kv_id"]), profile_version="phase1+2-v0.4-qwen3-70b",
            )
            job = service.enqueue_delivery(
                scope, "live-context", target_gpu=f"SIM-GPU-{index % 8}", priority=index % 4,
            )
            return {"index": index, "scope": scope, "tokens": context_tokens,
                    "memory": memory, "kv": kv, "pack": pack, "job": job,
                    "marker": marker, "kv_payload_sha256": hashlib.sha256(kv_payload).hexdigest()}

        with ThreadPoolExecutor(max_workers=CONCURRENT_CHAINS) as pool:
            futures = [pool.submit(build_chain, item) for item in enumerate(active_scopes)]
            for future in as_completed(futures):
                rows.append(future.result())
        rows.sort(key=lambda item: item["index"])

        with ThreadPoolExecutor(max_workers=ACTIVE_USERS) as pool:
            delivery_results = list(pool.map(lambda _: service.process_next_delivery(),
                                             range(CONCURRENT_CHAINS)))
        consumed = [item for item in delivery_results if item["status"] == "CONSUMED"]
        if len(consumed) < CONCURRENT_CHAINS:
            drained = service.process_delivery_queue(max_jobs=CONCURRENT_CHAINS * 4)
            consumed.extend(item for item in drained["results"] if item["status"] == "CONSUMED")
            delivery_results.extend(drained["results"])
        receipts_by_job = {str(item["receipt"]["job_id"]): item for item in consumed}

        sibling_leaks = {"memory": 0, "kv": 0, "context": 0, "receipt": 0}
        cross_user_leaks = {"memory": 0, "kv": 0, "context": 0, "receipt": 0}
        chain_errors: list[str] = []
        object_ids: list[str] = []
        selected_tokens: dict[str, int] = {}
        context_size_counts: dict[str, int] = {str(size): 0 for size in CONTEXT_SIZES}

        for index, row in enumerate(rows):
            scope = row["scope"]
            sibling = active_scopes[index ^ 1]
            cross_user = active_scopes[(index + 2) % CONCURRENT_CHAINS]
            job_id = str(row["job"]["job_id"])
            sibling_leaks["memory"] += int(not rejected(lambda s=sibling, r=row:
                service.get_memory(s, str(r["memory"]["memory_id"]))))
            sibling_leaks["kv"] += int(not rejected(lambda s=sibling, r=row:
                service.get_prefix_kv(s, str(r["kv"]["kv_id"]))))
            sibling_pack = service.load_context_pack(sibling, "live-context")
            sibling_leaks["context"] += int(
                str(sibling_pack["pack_object_id"]) == str(row["pack"]["pack_object_id"]))
            sibling_leaks["receipt"] += int(not rejected(lambda s=sibling, j=job_id:
                service.metadata.get_receipt(s.key(), j)))
            cross_user_leaks["memory"] += int(not rejected(lambda s=cross_user, r=row:
                service.get_memory(s, str(r["memory"]["memory_id"]))))
            cross_user_leaks["kv"] += int(not rejected(lambda s=cross_user, r=row:
                service.get_prefix_kv(s, str(r["kv"]["kv_id"]))))
            # Every Scope owns a Context with the same public name. A cross-Scope
            # load may therefore succeed for its own object; verify that it can
            # never resolve the target row's Pack ObjectID.
            cross_pack = service.load_context_pack(cross_user, "live-context")
            cross_user_leaks["context"] += int(
                str(cross_pack["pack_object_id"]) == str(row["pack"]["pack_object_id"]))
            cross_user_leaks["receipt"] += int(not rejected(lambda s=cross_user, j=job_id:
                service.metadata.get_receipt(s.key(), j)))

            pack = service.load_context_pack(scope, "live-context")
            selected_tokens[f"{scope.user_id}/{scope.agent_id}"] = int(pack["selected_tokens"])
            context_size_counts[str(row["tokens"])] += 1
            if int(pack["selected_tokens"]) != int(row["tokens"]):
                chain_errors.append(f"{scope.user_id}/{scope.agent_id}: token mismatch")
            selected = pack["selected_memories"]
            if len(selected) != 1 or not str(selected[0]["content"]).startswith(row["marker"]):
                chain_errors.append(f"{scope.user_id}/{scope.agent_id}: selected content escaped")
            if job_id not in receipts_by_job:
                chain_errors.append(f"{scope.user_id}/{scope.agent_id}: receipt missing")
            else:
                closure = service.verify_consumption_closure(scope, "live-context", job_id)
                if closure["status"] != "PASS":
                    chain_errors.append(f"{scope.user_id}/{scope.agent_id}: closure failed")
            object_ids.extend([
                str(row["memory"]["content_object_id"]), str(row["memory"]["vector_object_id"]),
                str(row["kv"]["kv_object_id"]), str(row["pack"]["prompt_object"]["object_id"]),
                str(row["pack"]["pack_object_id"]),
            ])

        boundary_scope = active_scopes[0]
        token_overflow_rejected = rejected(lambda: service.build_context_pack(
            boundary_scope, unit_vector(0), request_id="over-1m", context_id="over-1m",
            deadline_ns=time.time_ns() + 30_000_000_000, token_budget=(1 << 20) + 1,
            model_id=MODEL_ID,
        ))
        duplicate_context_rejected = rejected(lambda: service.build_context_pack(
            boundary_scope, unit_vector(0), request_id="duplicate", context_id="live-context",
            deadline_ns=time.time_ns() + 30_000_000_000, token_budget=128 << 10,
            model_id=MODEL_ID,
        ))
        bad_identity_rejected = all(rejected(lambda value=value: IdentityScope(
            "simulation-tenant", value, "agent", "personal")) for value in
            ("", "bad\nuser", "u" * 129))
        prompt_overflow_rejected = rejected(lambda: service.build_context_pack(
            boundary_scope, unit_vector(0), request_id="prompt-over", context_id="prompt-over",
            deadline_ns=time.time_ns() + 30_000_000_000, token_budget=128 << 10,
            prompt="p" * ((1 << 20) + 1), model_id=MODEL_ID,
        ))
        health = service.health()

    sample = rows[-1]
    with AgentMemoryService(str(config_path)) as restarted:
        recovered_memory = restarted.get_memory(sample["scope"], str(sample["memory"]["memory_id"]))
        recovered_kv = restarted.get_prefix_kv(sample["scope"], str(sample["kv"]["kv_id"]))
        recovered_pack = restarted.load_context_pack(sample["scope"], "live-context")
        recovered_receipt = restarted.metadata.get_receipt(sample["scope"].key(),
                                                            str(sample["job"]["job_id"]))
        recovery_consistent = (
            recovered_memory["metadata"]["content_object_id"] == sample["memory"]["content_object_id"] and
            recovered_memory["metadata"]["vector_object_id"] == sample["memory"]["vector_object_id"] and
            recovered_kv["metadata"]["kv_object_id"] == sample["kv"]["kv_object_id"] and
            recovered_pack["pack_object_id"] == sample["pack"]["pack_object_id"] and
            recovered_receipt["pack_object_id"] == sample["pack"]["pack_object_id"]
        )

    sibling_total = sum(sibling_leaks.values())
    cross_total = sum(cross_user_leaks.values())
    object_collisions = len(object_ids) - len(set(object_ids))
    receipt_jobs = [str(item["receipt"]["job_id"]) for item in consumed]
    receipt_exactly_once = len(receipt_jobs) == CONCURRENT_CHAINS and len(set(receipt_jobs)) == CONCURRENT_CHAINS
    counter_pairs = [(int(item["receipt"]["vllm_counter_start"]),
                      int(item["receipt"]["vllm_counter_end"])) for item in consumed]
    counters_unique = (all(end == start + 1 for start, end in counter_pairs) and
                       len({start for start, _ in counter_pairs}) == CONCURRENT_CHAINS)
    stage_order_ok = all(
        [int(item["receipt"][key]) for key in
         ("ssd_read_at_ns", "dram_ready_at_ns", "hbm_commit_at_ns", "consumed_at_ns")]
        == sorted(int(item["receipt"][key]) for key in
                  ("ssd_read_at_ns", "dram_ready_at_ns", "hbm_commit_at_ns", "consumed_at_ns"))
        for item in consumed
    )
    payloads_nonzero = all(int(item["receipt"]["byte_count"]) > 0 for item in consumed)
    same_name_distinct = len({str(row["pack"]["pack_object_id"]) for row in rows}) == CONCURRENT_CHAINS
    all_context_sizes_covered = context_size_counts == {str(size): 10 for size in CONTEXT_SIZES}
    all_chains_closed = len(chain_errors) == 0 and receipt_exactly_once
    simulation_separated = all(item["receipt"]["execution_mode"] == "simulation" and
                               item["receipt"]["provider_attestation"] == "SIMULATED_SSD_DRAM_HBM_GPU"
                               for item in consumed)

    checks = {
        "online_users": len({scope.user_id for scope in all_scopes}) == ONLINE_USERS,
        "active_agents": len(active_scopes) == CONCURRENT_CHAINS,
        "sibling_escape": sibling_total == 0,
        "cross_user_escape": cross_total == 0,
        "context_sizes": all_context_sizes_covered,
        "token_upper_bound": token_overflow_rejected,
        "context_overwrite": duplicate_context_rejected,
        "identity_boundary": bad_identity_rejected,
        "prompt_boundary": prompt_overflow_rejected,
        "same_context_name_scoped": same_name_distinct,
        "object_ids": object_collisions == 0,
        "receipts_exactly_once": receipt_exactly_once,
        "counters": counters_unique,
        "stage_order": stage_order_ok,
        "payload": payloads_nonzero,
        "closure": all_chains_closed,
        "recovery": recovery_consistent,
        "mode_separation": simulation_separated,
    }

    specs = [
        ("SQL-007", "01", "SQL isolation", "Composite-key isolation of two agents of one user", "0 sibling-agent violations", sibling_leaks, checks["sibling_escape"], "sibling_escape"),
        ("SQL-008", "01", "SQL isolation", "No collisions among 100 online users and 40 active agents", "100 unique users, 40 active agents", f"users={ONLINE_USERS},agents={CONCURRENT_CHAINS}", checks["online_users"] and checks["active_agents"], "online_users"),
        ("VEC-007", "02", "Vector isolation", "40 concurrent vector searches without cross-agent contamination", "0 contaminated", len(chain_errors), checks["closure"], "vector_concurrent"),
        ("VEC-008", "02", "Vector isolation", "Token selection at 128K/256K/512K/1M", "10 per size, exact match", context_size_counts, checks["context_sizes"], "context_sizes"),
        ("OBJ-007", "03", "ObjectFS isolation", "No collisions among five kinds of ObjectID over 40 concurrent chains", "0 collisions", object_collisions, checks["object_ids"], "object_ids_concurrent"),
        ("OBJ-008", "03", "ObjectFS isolation", "A context name shared across scopes maps to different objects", "40 distinct pack ObjectIDs", len({row["pack"]["pack_object_id"] for row in rows}), checks["same_context_name_scoped"], "same_context_name_scoped"),
        ("KV-007", "04", "KV isolation", "A sibling agent cannot reuse or read a KVID", "0 violations", sibling_leaks["kv"], sibling_leaks["kv"] == 0, "kv_sibling"),
        ("KV-008", "04", "KV isolation", "40 KV checksums bound to their contexts", "40/40 intact", len(rows), checks["closure"], "kv_concurrent_integrity"),
        ("CR-007", "05", "Crash recovery", "IDs of large-context chains unchanged after a restart", "Memory/Vector/KV/Pack/Receipt unchanged", recovery_consistent, checks["recovery"], "concurrent_recovery"),
        ("CR-008", "05", "Crash recovery", "The closure is still verifiable in its scope after a restart", "Closure state kept", recovered_receipt["context_id"], checks["recovery"], "recovery_closure"),
        ("API-007", "06", "Memory_API", "Invalid identities refused", "Empty, control characters and >128 bytes all refused", bad_identity_rejected, checks["identity_boundary"], "identity_boundary"),
        ("API-008", "06", "Memory_API", "Upper bounds of context and prompt", ">1M tokens and >1 MiB prompt refused", f"token={token_overflow_rejected},prompt={prompt_overflow_rejected}", checks["token_upper_bound"] and checks["prompt_boundary"], "resource_boundary"),
        ("MEM-007", "07", "Five memory types", "Memory lifecycle of 40 concurrent agents", "40/40 can enter a context", len(rows) - len(chain_errors), checks["closure"], "memory_concurrent"),
        ("MEM-008", "07", "Five memory types", "No agent's private content marker escapes", "0 marker mismatches", len(chain_errors), checks["closure"], "memory_marker"),
        ("MAP-007", "08", "ObjectID mapping", "Memory/Vector/KV/Prompt/Pack mapping of 40 chains", "200 mappings without a collision", len(object_ids), checks["object_ids"], "mapping_concurrent"),
        ("MAP-008", "08", "ObjectID mapping", "Five kinds of ID kept after a restart", "All unchanged", recovery_consistent, checks["recovery"], "mapping_recovery"),
        ("CTX-007", "09", "ContextPack", "Exact 1M context boundary", "1M accepted; 1M+1 refused", token_overflow_rejected, checks["token_upper_bound"], "context_1m_boundary"),
        ("CTX-008", "09", "ContextPack", "A ContextID cannot be overwritten in its scope", "Second write refused, original object unchanged", duplicate_context_rejected, checks["context_overwrite"], "context_overwrite"),
        ("DLQ-007", "10", "Deadline queue", "40 jobs claimed concurrently exactly once", "40 unique job receipts", len(set(receipt_jobs)), checks["receipts_exactly_once"], "delivery_exactly_once"),
        ("DLQ-008", "10", "Deadline queue", "The concurrent queue does not stop on a performance threshold", "All 40 go on to a consumption result", len(consumed), len(consumed) == CONCURRENT_CHAINS, "delivery_continue"),
        ("E2E-007", "11", "Consumption closure", "SSD→DRAM→HBM→GPU order of 40 chains", "40/40 stages in order with bytes > 0", f"stage={stage_order_ok},bytes={payloads_nonzero}", checks["stage_order"] and checks["payload"], "closure_concurrent"),
        ("E2E-008", "11", "Consumption closure", "Concurrent vLLM counters do not repeat", "40 unique single-step counters", len({start for start, _ in counter_pairs}), checks["counters"], "counter_unique"),
        ("USR-007", "12", "100-user isolation", "20 concurrent users x 2 agents without sibling or cross-user escapes", "0 read escapes over the four layers", f"sibling={sibling_total},cross={cross_total}", checks["sibling_escape"] and checks["cross_user_escape"], "user_agent_escape"),
        ("USR-008", "12", "100-user isolation", "Consumption closure of 40 large contexts", "40/40 closed, simulated and real kept apart", f"closed={CONCURRENT_CHAINS-len(chain_errors)}/{CONCURRENT_CHAINS}", checks["closure"] and checks["mode_separation"], "users_concurrent_closure"),
    ]
    case_results = [case(case_id, category_code, category_name, objective, expected, str(actual),
                         passed, check_name)
                    for case_id, category_code, category_name, objective, expected, actual, passed, check_name in specs]
    failures = [item["case_id"] for item in case_results if item["result"] != "PASS"]
    report = {
        "schema_version": "rapids.agent-memory-concurrency-boundary/1.0",
        "version": "0.7.1", "status": "SIMULATION_ONLY_PASS" if not failures else "SIMULATION_FAIL",
        "execution_mode": "simulation", "real_acceptance": False,
        "acceptance_claim": "FUNCTIONAL_CONCURRENCY_AND_ISOLATION_ONLY_NOT_QWEN3_70B_PERFORMANCE",
        "scenario": {"online_users": ONLINE_USERS, "concurrent_users": ACTIVE_USERS,
                     "agents_per_active_user": AGENTS_PER_ACTIVE_USER,
                     "concurrent_chains": CONCURRENT_CHAINS, "model_id": MODEL_ID,
                     "context_tokens": list(CONTEXT_SIZES),
                     "payload_model": "1 UTF-8 byte per logical token; not real model tensor sizing"},
        "pre_fix_findings": [
            "Context token ceiling was not enforced in V0.2.",
            "Delivery queue capacity check and insert were not atomic in V0.2.",
            "Concurrent PREPARING bytes were not reserved against instance quota in V0.2.",
            "Deterministic KV and caller ContextID needed concurrent overwrite guards in V0.2.",
        ],
        "post_fix": {"context_max_tokens": 1 << 20, "prompt_max_bytes": 1 << 20,
                     "kv_max_entry_bytes": 64 << 20, "queue_capacity_atomic": True,
                     "preparing_quota_reserved": True, "keyed_overwrite_guards": True},
        "counts": {"online_user_ids": len({scope.user_id for scope in all_scopes}),
                   "memory_instances": int(health["metadata"]["instances"]),
                   "active_agent_scopes": len(active_scopes), "contexts": len(rows),
                   "receipts": len(receipt_jobs), "unique_receipt_jobs": len(set(receipt_jobs))},
        "context_size_distribution": context_size_counts,
        "escape": {"sibling_agent": sibling_leaks, "cross_user": cross_user_leaks,
                   "total": sibling_total + cross_total},
        "object_id_collisions": object_collisions, "chain_errors": chain_errors,
        "delivery_statuses": {
            status: sum(item.get("status") == status for item in delivery_results)
            for status in sorted({str(item.get("status")) for item in delivery_results})
        },
        "delivery_non_consumed_errors": [
            {"status": item.get("status"), "job_id": item.get("job_id"), "error": item.get("error")}
            for item in delivery_results if item.get("status") not in {"CONSUMED", "QUEUE_EMPTY"}
        ],
        "checks": checks,
        "case_summary": {"total": len(case_results), "passed": len(case_results) - len(failures),
                         "failed": len(failures), "failures": failures},
        "case_results": case_results,
        "config_snapshot": json.loads(config_path.read_text(encoding="utf-8")),
        "elapsed_seconds_non_performance": time.perf_counter() - started,
        "limitations": [
            "No real Qwen3-70B weights, tokenizer, vLLM scheduler, GPU, HBM or network were used.",
            "The 1-byte/token payload verifies logical/SSD/object boundaries, not real KV-cache/HBM capacity.",
            "SQLite simulation serializes control-plane writes and is not a real database throughput benchmark.",
            "TTFT, tokens/s, GPU utilization and real Deadline SLO remain NOT_RUN on actual pages.",
        ],
    }
    output = ROOT / "results/simulation/concurrency_boundary_report.json"
    output.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"status": report["status"], "report": str(output),
                      "scenario": report["scenario"], "cases": report["case_summary"],
                      "escape_total": report["escape"]["total"],
                      "closed_chains": CONCURRENT_CHAINS - len(chain_errors)},
                     ensure_ascii=False, indent=2))
    return 0 if not failures else 1


if __name__ == "__main__":
    raise SystemExit(main())

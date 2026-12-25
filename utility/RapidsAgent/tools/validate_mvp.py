#!/usr/bin/env python3
from __future__ import annotations

import ast
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from agent_memory.config import load_config


def main() -> int:
    checks: list[dict[str, object]] = []

    def add(name: str, passed: bool, details: object = None) -> None:
        checks.append({"name": name, "pass": bool(passed), "details": details})

    compiled = subprocess.run([sys.executable, "-m", "compileall", "-q", "agent_memory", "ragssd", "tests", "tools"],
                              cwd=ROOT, capture_output=True, text=True)
    add("python_compile", compiled.returncode == 0, compiled.stderr)
    tests = subprocess.run([sys.executable, "-m", "unittest", "discover", "-s", "tests", "-v"],
                           cwd=ROOT, capture_output=True, text=True)
    passed = tests.stderr.count(" ... ok")
    add("unit_integration_tests", tests.returncode == 0 and passed >= 83,
        {"passed": passed, "tail": tests.stderr[-1500:]})
    simulation = subprocess.run([sys.executable, "tools/run_simulation.py"], cwd=ROOT,
                                capture_output=True, text=True)
    add("phase1_2_simulation", simulation.returncode == 0, simulation.stdout[-1000:] + simulation.stderr[-500:])
    report = json.loads((ROOT / "results/simulation/simulation_report.json").read_text())
    add("100_user_isolation", report["users"] >= 100 and report["cross_user_leaks"] == 0 and
        report["target_user_consumption_receipts"] == report["users"],
        {"users": report["users"], "receipts": report["target_user_consumption_receipts"]})
    add("memory_context_kv_closure_scale", report["target_user_memories"] == report["users"] and
        report["target_user_kv"] == report["users"] and report["target_user_context_packs"] == report["users"] and
        report["closed_loops"] == report["users"],
        {"memories": report["target_user_memories"], "kv": report["target_user_kv"],
         "contexts": report["target_user_context_packs"], "closed_loops": report["closed_loops"]})
    add("72_case_acceptance", report["case_summary"]["total"] == 72 and
        report["case_summary"]["passed"] == 72 and report["case_summary"]["failed"] == 0,
        report["case_summary"])
    concurrency = subprocess.run([sys.executable, "tools/run_concurrency_boundary_simulation.py"], cwd=ROOT,
                                 capture_output=True, text=True)
    add("concurrency_boundary_simulation", concurrency.returncode == 0,
        concurrency.stdout[-1200:] + concurrency.stderr[-800:])
    concurrent_report = json.loads(
        (ROOT / "results/simulation/concurrency_boundary_report.json").read_text())
    add("100_online_40_agent_boundary", concurrent_report["scenario"]["online_users"] == 100 and
        concurrent_report["scenario"]["concurrent_chains"] == 40 and
        concurrent_report["scenario"]["model_id"] == "Qwen3-70B" and
        concurrent_report["counts"]["receipts"] == 40,
        concurrent_report["scenario"])
    add("24_concurrency_cases", concurrent_report["case_summary"]["total"] == 24 and
        concurrent_report["case_summary"]["passed"] == 24 and
        concurrent_report["case_summary"]["failed"] == 0,
        concurrent_report["case_summary"])
    rmdp = subprocess.run([sys.executable, "tools/run_rmdp_protocol_acceptance.py"], cwd=ROOT,
                          capture_output=True, text=True)
    rmdp_report = json.loads((ROOT / "results/simulation/rmdp_protocol_acceptance.json").read_text())
    add("rmdp_secure_e2e_protocol", rmdp.returncode == 0 and
        rmdp_report["cases"] == {"total": 18, "passed": 18, "failed": 0} and
        rmdp_report["live_closure"]["closed_loop"] is True and
        rmdp_report["live_closure"]["final_state"] == "E2E_CLOSED",
        {"cases": rmdp_report["cases"], "live_closure": rmdp_report["live_closure"]})
    add("zero_user_agent_escape", concurrent_report["escape"]["total"] == 0,
        concurrent_report["escape"])
    add("context_128k_to_1m_boundary", concurrent_report["checks"]["context_sizes"] is True and
        concurrent_report["checks"]["token_upper_bound"] is True,
        concurrent_report["context_size_distribution"])
    add("failure_recovery_id_consistency", report["crash_recovery_id_consistent"] is True,
        report["crash_recovery_id_consistent"])
    add("no_rapids_vectordb", report["health"]["rapids_vectordb_enabled"] is False and
        report["health"]["vector_provider"] == "RAGSSD_PYTHON_COSINE_SCAN",
        report["health"]["vector_provider"])
    actual = json.loads((ROOT / "results/actual/actual_acceptance_NOT_RUN.json").read_text())
    add("simulation_actual_separation", actual["status"] == "NOT_RUN" and
        actual["ready_for_real_acceptance"] is False and report["real_acceptance"] is False, actual)
    real = json.loads((ROOT / "configs/agent-memory.real.jdbc.template.json").read_text())
    add("real_config_jdbc_fail_closed", real["execution"]["mode"] == "real" and
        real["metadata"]["provider"] == "jdbc" and
        real["object_store"]["provider"] == "ragssd" and
        real["delivery"]["provider"] == "external_gpu_evidence" and
        "password" not in real["metadata"]["jdbc"],
        real["metadata"]["provider"])
    contract_source = (ROOT / "agent_memory/runtime_contract.py").read_text()
    simulation_config = load_config(ROOT / "configs/agent-memory.simulation.example.json")
    add("dual_provider_runtime_contract", all(token in contract_source for token in
        ("DEPENDENCY_BLOCKED", "DEPENDENCY_RECOVERED", "jdbc", "ragssd")), None)
    add("sefs_reserved_not_usable", "RESERVED_OBJECT_STORE_PROVIDERS = (\"sefs\",)" in contract_source and
        simulation_config.object_store_provider == "ragssd_simulation", None)
    schema = (ROOT / "sql/001_agent_memory_schema.sql").read_text()
    add("sql_four_level_scope", all(schema.count(field) >= 6 for field in
        ("tenant_id", "user_id", "agent_id", "memory_space_id")), None)
    add("sql_kv_queue_receipt_schema", all(name in schema for name in
        ("am_kv_entry", "am_delivery_job", "am_consumption_receipt")), None)
    java = (ROOT / "java/src/com/rapidsagent/jdbc/JdbcBridge.java").read_text()
    add("java_jdbc_prepared_statements", "PreparedStatement" in java and "createStatement(" not in java,
        "credentials via environment")
    invoked = set()
    for installer in ("tools/install.py", "tools/one_click_install.py"):
        installer_tree = ast.parse((ROOT / installer).read_text())
        for node in ast.walk(installer_tree):
            if isinstance(node, ast.Call) and node.args and isinstance(node.args[0], ast.List):
                values = node.args[0].elts
                if values and isinstance(values[0], ast.Constant) and isinstance(values[0].value, str):
                    invoked.add(values[0].value)
    forbidden = {"mkfs", "wipefs", "fdisk", "sfdisk", "parted", "dd"}
    add("installer_no_raw_device_mutation", forbidden.isdisjoint(invoked), sorted(invoked))
    required_docs = ["README.md", "docs/ARCHITECTURE.md", "docs/DEPLOYMENT_GUIDE.md",
                     "docs/PYTHON_CONTEXT_PACK_API.md", "docs/PHASE1_2_ACCEPTANCE.md",
                     "docs/TEST_TEMPLATE_GUIDE.md", "docs/GPU_DELIVERY_PROVIDER_PROTOCOL.md",
                     "docs/RMDP_SECURE_E2E_PROTOCOL.md", "docs/RAGSSD_REAL_DEPLOYMENT.md",
                     "docs/MULTI_USER_WORKSPACE_INTEGRATION.md", "START_HERE.md", "FLEET.md", "MODELS.md"]
    add("documentation_complete", all((ROOT / path).stat().st_size > 1000 for path in required_docs), required_docs)
    one_click_source = (ROOT / "tools/one_click_install.py").read_text()
    add("one_click_autoscan_fail_closed", all(token in one_click_source for token in
        ("human_selection_limit", "silent_real_to_simulation_fallback", "safe_storage_candidates",
         "real site-gpu-consumer", "maximum is three")) and
        "tools/one_click_install.py" in (ROOT / "install.sh").read_text() and
        all((ROOT / path).is_file() for path in ("install-advanced.sh",
            "configs/one-click-site-profile.example.json",
            "configs/one-click-secrets.example.env")), None)
    one_click_actual_before = (ROOT / "results/actual/actual_acceptance_NOT_RUN.json").read_bytes()
    with tempfile.TemporaryDirectory(prefix="one-click-release-") as name:
        install_root = Path(name) / "host"
        one_click_report = ROOT / "results/simulation/one_click_install_validation.json"
        one_click = subprocess.run([
            sys.executable, "tools/one_click_install.py", "--mode", "simulation", "--yes",
            "--install-root", str(install_root), "--report", str(one_click_report),
        ], cwd=ROOT, capture_output=True, text=True)
        one_click_value = json.loads(one_click_report.read_text()) if one_click_report.is_file() else {}
        installed_config = install_root / "etc/rapids-agent-memory/config.json"
        installed_value = json.loads(installed_config.read_text()) if installed_config.is_file() else {}
        add("one_click_simulation_install", one_click.returncode == 0 and
            one_click_value.get("status") == "INSTALLED" and
            one_click_value.get("human_selection_count") == 0 and
            installed_value.get("execution", {}).get("mode") == "simulation" and
            (ROOT / "results/actual/actual_acceptance_NOT_RUN.json").read_bytes() == one_click_actual_before,
            {"status": one_click_value.get("status"),
             "human_selections": one_click_value.get("human_selection_count")})
    add("phase_contract_1536_top32", simulation_config.vector_dimensions == 1536 and
        simulation_config.top_k == 32 and simulation_config.metadata_provider == "sqlite_simulation" and
        simulation_config.delivery_provider == "simulation",
        {"dimensions": simulation_config.vector_dimensions, "top_k": simulation_config.top_k,
         "delivery": simulation_config.delivery_provider})
    rmdp_source = (ROOT / "agent_memory/rmdp.py").read_text()
    add("rmdp_fail_closed_config", simulation_config.rmdp_enabled is True and
        all(stage in rmdp_source for stage in ("DB_COMMITTED", "OBJECTS_SEALED", "CONTEXT_READY",
                                               "SSD_READ", "DRAM_READY", "HBM_COMMITTED",
                                               "GPU_CONSUMED", "E2E_CLOSED")),
        {"policy": simulation_config.rmdp_policy_version,
         "ticket_ttl_seconds": simulation_config.rmdp_ticket_ttl_seconds})
    status = "PASS" if all(item["pass"] for item in checks) else "FAIL"
    validation = {"schema_version": "rapids.agent-memory-validation/5.1", "version": "0.7.1",
                  "status": status, "checks_passed": sum(bool(item["pass"]) for item in checks),
                  "checks_total": len(checks), "checks": checks}
    output = ROOT / "results/validation_report.json"
    output.write_text(json.dumps(validation, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"status": status, "checks_passed": validation["checks_passed"],
                      "checks_total": validation["checks_total"], "report": str(output)}, indent=2))
    return 0 if status == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())

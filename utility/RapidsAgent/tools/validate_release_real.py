#!/usr/bin/env python3
from __future__ import annotations

import ast
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main() -> int:
    checks: list[dict[str, object]] = []
    def add(name: str, passed: bool, details: object = None) -> None:
        checks.append({"name": name, "pass": bool(passed), "details": details})
    compiled = subprocess.run([sys.executable, "-m", "compileall", "-q", "agent_memory", "ragssd", "tools"],
                              cwd=ROOT, capture_output=True, text=True)
    add("python_compile", compiled.returncode == 0, compiled.stderr)
    real = subprocess.run([sys.executable, "tools/run_ragssd_real_acceptance.py"], cwd=ROOT,
                          capture_output=True, text=True)
    add("ragssd_real_acceptance_execution", real.returncode == 0, real.stdout[-1500:] + real.stderr[-500:])
    report = json.loads((ROOT / "results/actual/ragssd_real_acceptance.json").read_text())
    add("no_simulation_used", report["execution_mode"] == "real" and report["simulation_used"] is False, None)
    add("real_core_cases", report["summary"]["passed"] >= 9 and report["summary"]["failed"] == 0,
        report["summary"])
    add("actual_storage_identity_recorded", bool(report["backing_storage"]["device"]) and
        bool(report["backing_storage"]["filesystem_type"]), report["backing_storage"])
    add("pack_eof_and_restart_cases", all(next(item for item in report["cases"] if item["case_id"] == case)["status"]
        == "PASS" for case in ("RFS-REAL-006", "RFS-REAL-007")), None)
    add("environment_blockers_not_faked", report["summary"]["blocked"] >= 3 and
        report["full_memory_fabric_real_acceptance"] is False, None)
    required = ["ragssd/filesystem.py", "ragssd/fuse_mount.py", "ragssd/metadata.py", "ragssd/packstore.py",
                "ragssd/array.py", "ragssd/cli.py", "install-ragssd.sh", "tools/install_ragssd.py",
                "configs/ragssd.real.template.json", "docs/RAGSSD_REAL_DEPLOYMENT.md"]
    add("ragssd_complete_package_surface", all((ROOT / path).is_file() for path in required), required)
    ast.parse((ROOT / "tools/install_ragssd.py").read_text())
    source = (ROOT / "tools/install_ragssd.py").read_text()
    add("installer_no_raw_device_mutation", all(token not in source for token in
        ("mkfs", "wipefs", "fdisk", "sfdisk", "parted", " dd ")), None)
    actual = json.loads((ROOT / "results/actual/actual_acceptance_NOT_RUN.json").read_text())
    add("full_platform_actual_not_faked", actual["status"] == "NOT_RUN" and
        report["full_memory_fabric_real_acceptance"] is False, None)
    status = "PASS" if all(item["pass"] for item in checks) else "FAIL"
    result = {"schema_version": "rapids.real-release-validation/1.0", "version": "0.7.1",
              "status": status, "simulation_used": False,
              "checks_passed": sum(item["pass"] for item in checks), "checks_total": len(checks),
              "checks": checks}
    output = ROOT / "results/actual/real_release_validation.json"
    output.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"status": status, "checks_passed": result["checks_passed"],
                      "checks_total": result["checks_total"], "report": str(output)}, indent=2))
    return 0 if status == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())

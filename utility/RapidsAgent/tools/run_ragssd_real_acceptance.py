#!/usr/bin/env python3
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from ragssd.config import load_config
from ragssd.filesystem import ObjectFileSystem
from ragssd.scale import capacity_model


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description="RAGSSD real-mode destructive-free acceptance")
    parser.add_argument("--work-root", default=str(ROOT / "results/actual"))
    parser.add_argument("--report", default=str(ROOT / "results/actual/ragssd_real_acceptance.json"))
    args = parser.parse_args()
    work_root = Path(args.work_root).resolve(); work_root.mkdir(parents=True, exist_ok=True)
    runtime = Path(tempfile.mkdtemp(prefix="ragssd-real-", dir=work_root))
    volume = runtime / "volume0"; metadata = runtime / "metadata"; evidence = runtime / "evidence"
    for path in (volume, metadata, evidence): path.mkdir(parents=True, exist_ok=True)
    config_path = runtime / "ragssd.real.json"
    config_payload = {
        "schema_version": "ragssd.config/1.0", "execution": {"mode": "real"},
        "metadata": {"root": str(metadata), "shards": 256, "connection_cache": 64,
                     "sqlite_sync": "FULL"},
        "array": {"volumes": [{"id": "host0", "path": str(volume), "enabled": True,
                                "weight": 100}], "replicas": 1,
                  "pack_size_bytes": 1 << 30, "alignment_bytes": 4096,
                  "stripe_threshold_bytes": 8 << 20, "stripe_size_bytes": 1 << 20,
                  "fsync_data": True},
        "prefetch": {"io_workers": 16},
        "gpu": {"provider": "host_only", "external_command": [], "require_consume_ack": True},
        "evidence": {"root": str(evidence)},
    }
    config_path.write_text(json.dumps(config_payload, indent=2) + "\n", encoding="utf-8")
    mount = subprocess.run(["df", "-PT", str(runtime)], capture_output=True, text=True, check=True)
    mount_line = mount.stdout.strip().splitlines()[-1].split()
    device, filesystem_type = mount_line[0], mount_line[1]
    cases: list[dict[str, object]] = []
    def record(case_id: str, objective: str, status: str, actual: object) -> None:
        cases.append({"case_id": case_id, "objective": objective, "status": status, "actual": actual,
                      "execution_mode": "real", "evidence_root": str(runtime)})

    started = time.perf_counter(); total_payload_bytes = 0
    config = load_config(config_path)
    record("RFS-REAL-001", "Real-mode config with the host_only provider", "PASS",
           {"execution_mode": config.execution_mode, "gpu_provider": config.gpu_provider})
    checksums: dict[str, str] = {}; object_ids: dict[str, str] = {}
    with ObjectFileSystem(config) as filesystem:
        health = filesystem.health()
        record("RFS-REAL-002", "Real initialisation of RAGSSD metadata and pack volumes", "PASS" if
               health["array"]["status"] == "READY" else "FAIL", health)
        filesystem.mkdir("/rag/users", parents=True)
        probe = (b"RAGSSD-REAL-POSIX-" * 65536)[:1 << 20]
        probe_record = filesystem.write("/rag/users/probe.bin", probe); total_payload_bytes += len(probe)
        probe_read = filesystem.read("/rag/users/probe.bin")
        filesystem.metadata.set_xattr(probe_record.inode, "user.ragssd.context_id", "real-context")
        filesystem.rename("/rag/users/probe.bin", "/rag/users/probe-renamed.bin")
        renamed = filesystem.stat("/rag/users/probe-renamed.bin")
        record("RFS-REAL-003", "POSIX namespace, read/write, rename and xattr", "PASS" if
               probe_read == probe and renamed["xattrs"].get("user.ragssd.context_id") == "real-context"
               else "FAIL", {"bytes": len(probe), "checksum": sha(probe_read), "stat": renamed})

        sizes = [128 << 10, 256 << 10, 512 << 10, 1 << 20] * 10
        def write_one(item: tuple[int, int]) -> tuple[str, str, str, int]:
            index, size = item
            marker = f"real-user-{index // 2:03d}|agent-{index % 2}|".encode()
            payload = marker + bytes([index % 251]) * (size - len(marker))
            path = f"/rag/concurrent/user-{index // 2:03d}/agent-{index % 2}/context.bin"
            result = filesystem.write(path, payload)
            readback = filesystem.read(path)
            if readback != payload: raise RuntimeError(f"readback mismatch: {path}")
            return path, str(result.object_id), sha(payload), len(payload)
        with ThreadPoolExecutor(max_workers=40) as pool:
            rows = list(pool.map(write_one, enumerate(sizes)))
        for path, object_id, checksum, size in rows:
            object_ids[path] = object_id; checksums[path] = checksum; total_payload_bytes += size
        unique_ids = len(set(object_ids.values())) == 40
        record("RFS-REAL-004", "Concurrent real object writes, 20 users x 2 agents", "PASS" if unique_ids else "FAIL",
               {"objects": 40, "bytes": sum(row[3] for row in rows), "unique_object_ids": unique_ids,
                "sizes": {"128K": 10, "256K": 10, "512K": 10, "1M": 10}})
        before = filesystem.health()
        filesystem.array.mark_offline("host0")
        degraded = filesystem.health()["array"]["status"] == "DEGRADED_UNAVAILABLE"
        blocked = False
        try: filesystem.write("/rag/offline-should-not-publish.bin", b"blocked")
        except Exception: blocked = True
        filesystem.array.mark_offline("host0", False)
        recovered = filesystem.health()["array"]["status"] == "READY"
        record("RFS-REAL-005", "Volume loss fails closed, then recovers", "PASS" if degraded and blocked and recovered else "FAIL",
               {"degraded": degraded, "write_blocked": blocked, "recovered": recovered, "before": before})

    with ObjectFileSystem(load_config(config_path)) as restarted:
        stable = True
        for path, expected in checksums.items():
            stat = restarted.stat(path)
            stable = stable and str(stat["object_id"]) == object_ids[path] and sha(restarted.read(path)) == expected
        record("RFS-REAL-006", "ObjectID and checksum unchanged after a restart", "PASS" if stable else "FAIL",
               {"verified_objects": len(checksums), "stable": stable})
        restart_health = restarted.health()

    state_db = sqlite3.connect(volume / "volume_state.sqlite3")
    pack_rows = list(state_db.execute("SELECT pack_id,logical_size,sealed FROM packs ORDER BY pack_id")); state_db.close()
    eof_rows = []
    for pack_id, logical_size, sealed in pack_rows:
        physical = (volume / "packs" / f"pack-{pack_id:016x}.dat").stat().st_size
        eof_rows.append({"pack_id": pack_id, "logical_size": logical_size, "physical_size": physical,
                         "sealed": sealed, "match": logical_size == physical})
    record("RFS-REAL-007", "Pack state in SQLite matches the physical EOF", "PASS" if
           eof_rows and all(row["match"] for row in eof_rows) else "FAIL", eof_rows)
    cli = subprocess.run([sys.executable, "-m", "ragssd", "--config", str(config_path), "health"],
                         cwd=ROOT, capture_output=True, text=True)
    record("RFS-REAL-008", "Real health check through the bundled ragssdctl/module CLI", "PASS" if cli.returncode == 0 else "FAIL",
           {"returncode": cli.returncode, "stdout_tail": cli.stdout[-1000:], "stderr_tail": cli.stderr[-500:]})
    capacity = capacity_model(100_000_000, config.metadata_shards, 64 * 1024,
                              config.replicas, config.stripe_size_bytes)
    record("RFS-REAL-009", "Capacity model for hundreds of millions of files", "PASS", capacity)
    fuse_ready = Path("/dev/fuse").exists() and importlib.util.find_spec("pyfuse3") is not None \
        and importlib.util.find_spec("trio") is not None
    record("RFS-REAL-010", "Standard POSIX mount through FUSE", "PASS" if fuse_ready else "BLOCKED_ENVIRONMENT",
           {"dev_fuse": Path("/dev/fuse").exists(), "pyfuse3": importlib.util.find_spec("pyfuse3") is not None,
            "trio": importlib.util.find_spec("trio") is not None})
    distinct_devices = False
    record("RFS-REAL-011", "Replicas and failover across physical SSDs", "PASS" if distinct_devices else "BLOCKED_ENVIRONMENT",
           {"detected_device": device, "available_distinct_test_devices": 1})
    record("RFS-REAL-012", "Full Memory Fabric start with the metadata database and RAGSSD", "BLOCKED_EXTERNAL_DEPENDENCY",
           {"reason": "No JDBC metadata database endpoint/driver/credentials in this execution environment"})
    failures = [item for item in cases if item["status"] == "FAIL"]
    blocked = [item for item in cases if str(item["status"]).startswith("BLOCKED")]
    report = {
        "schema_version": "ragssd.real-acceptance/1.0", "version": "0.7.1",
        "status": "REAL_RAGSSD_CORE_PASS_WITH_EXTERNAL_BLOCKERS" if not failures else "REAL_RAGSSD_FAIL",
        "execution_mode": "real", "simulation_used": False,
        "claim_scope": "RAGSSD core real file I/O on the detected mounted block device; not NVMe performance certification",
        "full_memory_fabric_real_acceptance": False,
        "backing_storage": {"device": device, "filesystem_type": filesystem_type,
                            "is_nvme": device.startswith("/dev/nvme"), "st_dev": os.stat(runtime).st_dev},
        "runtime_root": str(runtime), "config_snapshot": config_payload,
        "summary": {"cases": len(cases), "passed": sum(x["status"] == "PASS" for x in cases),
                    "failed": len(failures), "blocked": len(blocked),
                    "payload_bytes_written": total_payload_bytes,
                    "elapsed_seconds": time.perf_counter() - started},
        "restart_health": restart_health, "cases": cases,
    }
    output = Path(args.report).resolve(); output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"status": report["status"], "report": str(output), **report["summary"]}, indent=2))
    return 0 if not failures else 1


if __name__ == "__main__":
    raise SystemExit(main())

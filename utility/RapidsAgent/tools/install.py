#!/usr/bin/env python3
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_RAPIDS_JDBC_JAR = ROOT / "vendor/se/rapidsse-jdbc-2.0.1.jar"
DEFAULT_RAPIDS_JDBC_CLASS = "io.rocepool.rapidsse.jdbc.Driver"
sys.path.insert(0, str(ROOT))

from agent_memory.service import AgentMemoryService, IdentityScope
from ragssd.util import atomic_json


class InstallError(RuntimeError):
    pass


def rooted(path: Path, root: Path) -> Path:
    path = path.resolve()
    return path if root == Path("/") else root / path.relative_to("/")


def run(command: list[str]) -> subprocess.CompletedProcess[str]:
    completed = subprocess.run(command, capture_output=True, text=True)
    if completed.returncode:
        raise InstallError(f"command failed: {' '.join(command)}\n{completed.stderr[-2000:]}")
    return completed


def validate_ssds(paths: list[Path], simulation: bool) -> list[Path]:
    if not paths:
        raise InstallError("at least one --ssd mounted directory is required")
    result: list[Path] = []
    sources: list[str] = []
    for source in paths:
        path = source.resolve()
        if not path.is_dir() or not os.access(path, os.W_OK | os.X_OK):
            raise InstallError(f"SSD directory does not exist or is not writable: {path}")
        if path in result:
            raise InstallError(f"duplicate SSD directory: {path}")
        if not simulation:
            completed = run(["findmnt", "-J", "-T", str(path)])
            item = json.loads(completed.stdout).get("filesystems", [{}])[0]
            target = str(item.get("target", "")); device = str(item.get("source", ""))
            if target in {"/", "/boot", "/boot/efi"}:
                raise InstallError(f"refusing root/system filesystem for Agent Memory data: {path}")
            if str(item.get("fstype", "")) in {"overlay", "tmpfs", "ramfs"}:
                raise InstallError(f"refusing non-persistent filesystem for Agent Memory data: {path}")
            sources.append(device)
        result.append(path)
    if not simulation and len(set(sources)) != len(sources):
        raise InstallError("each --ssd must resolve to a distinct mounted filesystem")
    return result


def copy_program(prefix: Path) -> None:
    prefix.mkdir(parents=True, exist_ok=True)
    shutil.copytree(ROOT, prefix, dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("__pycache__", "*.pyc", ".git", "runtime", "outputs"))


def installed_file(source: Path, prefix: Path, folder: str) -> Path:
    """Return the copied in-prefix file, copying external site files when needed."""
    resolved = source.expanduser().resolve()
    try:
        relative = resolved.relative_to(ROOT)
        target = prefix / relative
    except ValueError:
        target = prefix / folder / resolved.name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(resolved, target)
    if not target.is_file():
        raise InstallError(f"installed file is missing after copy: {target}")
    return target


def write_runtime_env(path: Path) -> None:
    keys = ("RAPIDS_JDBC_USER", "RAPIDS_JDBC_PASSWORD", "RMDP_HMAC_KEY", "RMDP_PROVIDER_HMAC_KEY")
    missing = [key for key in keys if not os.environ.get(key)]
    if missing:
        raise InstallError("cannot persist runtime environment; missing " + ", ".join(missing))
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix=".runtime.env.", dir=path.parent)
    try:
        os.fchmod(descriptor, 0o600)
        with os.fdopen(descriptor, "w", encoding="utf-8") as stream:
            for key in keys:
                value = os.environ[key]
                if "\n" in value or "\x00" in value:
                    raise InstallError(f"{key} contains a forbidden newline or NUL")
                stream.write(f"{key}={value}\n")
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
        path.chmod(0o600)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


def wrapper_text(prefix: Path, config_path: Path, runtime_env_path: Path) -> str:
    return """#!/usr/bin/env bash
set -euo pipefail
RUNTIME_ENV=%s
if [[ -f "$RUNTIME_ENV" ]]; then
  while IFS= read -r line || [[ -n "$line" ]]; do
    [[ -z "$line" || "$line" == \\#* ]] && continue
    key="${line%%%%=*}"
    value="${line#*=}"
    case "$key" in
      RAPIDS_JDBC_USER|RAPIDS_JDBC_PASSWORD|RMDP_HMAC_KEY|RMDP_PROVIDER_HMAC_KEY)
        export "$key=$value"
        ;;
      *)
        echo "Refusing unsupported key in $RUNTIME_ENV: $key" >&2
        exit 78
        ;;
    esac
  done < "$RUNTIME_ENV"
fi
exec %s/bin/amctl --config %s "$@"
""" % (runtime_env_path, prefix, config_path)


def ensure_jdk() -> None:
    if shutil.which("javac"):
        return
    if shutil.which("apt-get"):
        run(["apt-get", "update"]); run(["apt-get", "install", "-y", "openjdk-17-jdk-headless"])
    elif shutil.which("dnf"):
        run(["dnf", "install", "-y", "java-17-openjdk-devel"])
    elif shutil.which("zypper"):
        run(["zypper", "--non-interactive", "install", "java-17-openjdk-devel"])
    if not shutil.which("javac"):
        raise InstallError("JDK 17 javac is required to build the JDBC bridge")


def parser() -> argparse.ArgumentParser:
    root = argparse.ArgumentParser(description="Install Phase 1+2 Agent Memory over a JDBC metadata database and RAGSSD")
    root.add_argument("--ssd", action="append", required=True, type=Path,
                      help="already-mounted SSD directory; repeat for multiple SSDs")
    root.add_argument("--replicas", type=int, default=1)
    root.add_argument("--jdbc-url")
    root.add_argument("--jdbc-driver-jar", type=Path, default=DEFAULT_RAPIDS_JDBC_JAR)
    root.add_argument("--jdbc-driver-class", default=DEFAULT_RAPIDS_JDBC_CLASS)
    root.add_argument("--delivery-command-json",
                      help="JSON string array for the real GPU evidence provider")
    root.add_argument("--persist-runtime-env", action="store_true",
                      help="write four required runtime variables to owner-only runtime.env")
    root.add_argument("--no-schema-init", action="store_true")
    root.add_argument("--prefix", type=Path, default=Path("/opt/rapids-agent-memory"))
    root.add_argument("--config", type=Path, default=Path("/etc/rapids-agent-memory/config.json"))
    root.add_argument("--simulation", action="store_true", help=argparse.SUPPRESS)
    root.add_argument("--install-root", type=Path, default=Path("/"), help=argparse.SUPPRESS)
    return root


def main(argv: list[str] | None = None) -> int:
    args = parser().parse_args(argv)
    try:
        simulation = bool(args.simulation)
        install_root = args.install_root.resolve()
        if install_root != Path("/") and not simulation:
            raise InstallError("--install-root is simulation-only")
        if not simulation and os.geteuid() != 0:
            raise InstallError("real installation requires root; rerun with sudo")
        if simulation:
            install_root.mkdir(parents=True, exist_ok=True)
        else:
            missing = [name for name, value in (("--jdbc-url", args.jdbc_url),) if not value]
            if missing:
                raise InstallError("real installation requires " + ", ".join(missing))
            if "RAPIDS_JDBC_USER" not in os.environ or "RAPIDS_JDBC_PASSWORD" not in os.environ:
                raise InstallError("export RAPIDS_JDBC_USER and RAPIDS_JDBC_PASSWORD before real installation")
            if "RMDP_HMAC_KEY" not in os.environ or "RMDP_PROVIDER_HMAC_KEY" not in os.environ:
                raise InstallError("real installation requires RMDP_HMAC_KEY and RMDP_PROVIDER_HMAC_KEY")
            if os.environ["RMDP_HMAC_KEY"] == os.environ["RMDP_PROVIDER_HMAC_KEY"]:
                raise InstallError("RMDP_HMAC_KEY and RMDP_PROVIDER_HMAC_KEY must be different")
            if not args.jdbc_driver_jar.resolve().is_file():
                raise InstallError(f"JDBC driver JAR not found: {args.jdbc_driver_jar.resolve()}")
            if not str(args.jdbc_url).startswith("jdbc:se://"):
                raise InstallError("JDBC metadata database URL must use jdbc:se://HOST:PORT")
        ssds = validate_ssds(args.ssd, simulation)
        if args.replicas < 1 or args.replicas > len(ssds):
            raise InstallError("--replicas must be between 1 and the number of SSDs")
        prefix = rooted(args.prefix, install_root); config_path = rooted(args.config, install_root)
        wrapper = rooted(Path("/usr/local/bin/amctl"), install_root)
        state_path = rooted(Path("/etc/rapids-agent-memory/install-state.json"), install_root)
        runtime_env_path = rooted(Path("/etc/rapids-agent-memory/runtime.env"), install_root)
        copy_program(prefix)
        installed_driver_jar = args.jdbc_driver_jar.resolve()
        delivery_command: list[str] = []
        if not simulation:
            installed_driver_jar = installed_file(args.jdbc_driver_jar, prefix, "vendor/site-jdbc")
            try:
                parsed_command = json.loads(args.delivery_command_json or "[]")
            except json.JSONDecodeError as error:
                raise InstallError(f"--delivery-command-json is invalid: {error}") from error
            if not isinstance(parsed_command, list) or not parsed_command or not all(
                    isinstance(item, str) and item for item in parsed_command):
                raise InstallError("real installation requires a non-empty string array --delivery-command-json")
            executable = Path(parsed_command[0]).expanduser()
            if "/" in parsed_command[0]:
                if not executable.is_file() or not os.access(executable, os.X_OK):
                    raise InstallError(f"GPU evidence provider is missing or not executable: {executable}")
            elif not shutil.which(parsed_command[0]):
                raise InstallError(f"GPU evidence provider is not on PATH: {parsed_command[0]}")
            delivery_command = list(parsed_command)
            if "/" in delivery_command[0]:
                try:
                    relative_provider = Path(delivery_command[0]).resolve().relative_to(ROOT)
                    delivery_command[0] = str(prefix / relative_provider)
                except ValueError:
                    pass
            ensure_jdk(); run(["bash", str(prefix / "java/build.sh")])
        for path in ssds:
            (path / ".agent-memory/data").mkdir(parents=True, exist_ok=True)
        first = ssds[0]
        ragssd_path = config_path.parent / "ragssd.json"
        ragssd = {
            "schema_version": "ragssd.config/1.0",
            "execution": {"mode": "simulation" if simulation else "real"},
            "metadata": {"root": str(first / ".agent-memory/ragssd-metadata"), "shards": 256,
                         "connection_cache": 64, "sqlite_sync": "FULL"},
            "array": {"volumes": [{"id": f"ssd{i}", "path": str(path / ".agent-memory/data"),
                                      "enabled": True, "weight": 100} for i, path in enumerate(ssds)],
                      "replicas": args.replicas, "pack_size_bytes": 1 << 30,
                      "alignment_bytes": 4096, "stripe_threshold_bytes": 8 << 20,
                      "stripe_size_bytes": 1 << 20, "fsync_data": True},
            "prefetch": {"io_workers": max(8, len(ssds) * 8)},
            "gpu": {"provider": "simulation" if simulation else "host_only", "external_command": [],
                    "require_consume_ack": True},
            "evidence": {"root": str(first / ".agent-memory/ragssd-evidence")},
        }
        atomic_json(ragssd_path, ragssd)
        metadata: dict[str, Any]
        if simulation:
            metadata = {"provider": "sqlite_simulation",
                        "sqlite_path": str(first / ".agent-memory/metadata-simulation.sqlite3"),
                        "schema_path": str(prefix / "sql/001_agent_memory_schema.sql"),
                        "auto_initialize_schema": True}
        else:
            metadata = {"provider": "jdbc", "schema_path": str(prefix / "sql/001_agent_memory_schema.sql"),
                        "auto_initialize_schema": not args.no_schema_init,
                        "jdbc": {"url": args.jdbc_url,
                                 "driver_jar": str(installed_driver_jar),
                                 "driver_class": args.jdbc_driver_class,
                                 "user_env": "RAPIDS_JDBC_USER", "password_env": "RAPIDS_JDBC_PASSWORD",
                                 "java_command": "java", "bridge_classpath": str(prefix / "java/build/classes")}}
        config = {"schema_version": "rapids.agent-memory-config/1.0",
                  "execution": {"mode": "simulation" if simulation else "real"},
                  "metadata": metadata, "object_store": {
                      "provider": "ragssd_simulation" if simulation else "ragssd",
                      "ragssd_config": str(ragssd_path), "reserved_future_providers": ["sefs"]},
                  "vectors": {"dimensions": 1536, "max_memories_per_scan": 10000},
                  "context_pack": {"top_k": 32, "default_token_budget": 8192,
                                   "max_token_budget": 1048576, "max_prompt_bytes": 1048576},
                  "kv": {"max_entry_bytes": 67108864},
                  "delivery": {"provider": "simulation" if args.simulation else "external_gpu_evidence",
                               "external_command": [] if args.simulation else delivery_command,
                               "max_retries": 3, "retry_backoff_ms": 25,
                               "queue_capacity": 4096, "high_watermark": 3072},
                  "security": {"instance_quota_bytes": 1 << 30,
                               "rmdp": {"enabled": True, "key_env": "RMDP_HMAC_KEY",
                                        "provider_key_env": "RMDP_PROVIDER_HMAC_KEY",
                                        "ticket_ttl_seconds": 3600,
                                        "policy_version": "rmdp-policy-v1"}},
                  "evidence": {"root": str(first / ".agent-memory/evidence")}}
        atomic_json(config_path, config)
        if not simulation and args.persist_runtime_env:
            write_runtime_env(runtime_env_path)
        wrapper.parent.mkdir(parents=True, exist_ok=True)
        wrapper.write_text(wrapper_text(prefix, config_path, runtime_env_path), encoding="utf-8")
        wrapper.chmod(0o755)
        with AgentMemoryService(str(config_path)) as service:
            health = service.health()
            if simulation:
                scope = IdentityScope("installer-test", "new-user", "assistant")
                service.create_instance(scope)
                vector = [1.0] + [0.0] * 1535
                service.put_memory(scope, "one-command installer smoke", vector, priority=0)
                pack = service.build_context_pack(scope, vector, request_id="installer-smoke",
                                                  deadline_ns=__import__("time").time_ns() + 5_000_000_000)
                verification = {"status": "SIMULATION_ONLY_PASS", "context_id": pack["context_id"],
                                "real_acceptance": False}
            else:
                verification = {"status": "REAL_JDBC_AND_RAGSSD_INITIALIZED",
                                "hbm_gpu_acceptance": "NOT_IN_PHASE_1_2"}
        state = {"schema_version": "rapids.agent-memory-install-state/1.0", "version": "0.7.1",
                 "execution_mode": "simulation" if simulation else "real", "config": str(config_path),
                 "ssds": [str(path) for path in ssds], "health": health, "verification": verification,
                 "runtime_env": str(runtime_env_path) if (not simulation and args.persist_runtime_env) else None,
                 "safety": {"raw_devices_modified": False, "formatted": False, "existing_data_deleted": False},
                 "rapids_vectordb_enabled": False}
        atomic_json(state_path, state)
        print(json.dumps({"status": "SIMULATION_ONLY_INSTALLED" if simulation else "INSTALLED",
                          "config": str(config_path), "verification": verification,
                          "runtime_env": str(runtime_env_path) if (not simulation and args.persist_runtime_env) else None,
                          "next": "amctl --tenant TENANT --user USER --agent AGENT create-instance",
                          "safety": state["safety"]}, ensure_ascii=False, indent=2))
        return 0
    except Exception as error:
        print(json.dumps({"status": "INSTALL_FAILED", "error": str(error),
                          "safety": "Installer never partitions, formats, wipes or mounts raw devices."},
                         ensure_ascii=False, indent=2))
        return 2


if __name__ == "__main__":
    raise SystemExit(main())

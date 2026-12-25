#!/usr/bin/env python3
from __future__ import annotations

import argparse
import json
import os
import re
import secrets
import shutil
import subprocess
import sys
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_JDBC_JAR = ROOT / "vendor/se/rapidsse-jdbc-2.0.1.jar"
DEFAULT_DRIVER_CLASS = "io.rocepool.rapidsse.jdbc.Driver"
VERSION = "0.7.1"
ALLOWED_SECRET_KEYS = (
    "RAPIDS_JDBC_USER",
    "RAPIDS_JDBC_PASSWORD",
    "RMDP_HMAC_KEY",
    "RMDP_PROVIDER_HMAC_KEY",
)
PERSISTENT_FILESYSTEMS = {"ext4", "xfs", "btrfs", "f2fs", "zfs"}
REJECTED_FILESYSTEMS = {
    "", "autofs", "cgroup", "cgroup2", "configfs", "debugfs", "devpts", "devtmpfs",
    "efivarfs", "fusectl", "hugetlbfs", "mqueue", "nsfs", "overlay", "proc", "pstore",
    "ramfs", "securityfs", "squashfs", "sysfs", "tmpfs", "tracefs",
}
SYSTEM_TARGETS = {"/", "/boot", "/boot/efi"}
SYSTEM_PREFIXES = ("/proc", "/sys", "/dev", "/run", "/snap")


class OneClickError(RuntimeError):
    pass


@dataclass(frozen=True)
class StorageCandidate:
    path: str
    source: str
    fstype: str
    score: int
    origin: str


@dataclass
class InstallPlan:
    mode: str
    ssds: list[str]
    replicas: int
    jdbc_url: str | None
    jdbc_driver_jar: str
    jdbc_driver_class: str
    delivery_command: list[str]
    prefix: str
    config: str
    install_root: str
    persist_runtime_env: bool
    blockers: list[str]
    warnings: list[str]

    def sanitized(self) -> dict[str, Any]:
        value = asdict(self)
        value["jdbc_url"] = "jdbc:se://CONFIGURED" if self.jdbc_url else None
        return value


class PromptBudget:
    """Counts selection/confirmation prompts; site facts must come from scan/profile/env."""

    def __init__(self, limit: int = 3):
        self.limit = limit
        self.used = 0

    def ask(self, message: str, choices: set[str], default: str | None = None) -> str:
        if self.used >= self.limit:
            raise OneClickError("interactive selection budget exceeded; maximum is three")
        self.used += 1
        while True:
            answer = input(message).strip().upper()
            if not answer and default:
                answer = default
            if answer in choices:
                return answer
            print("Enter one character: " + "/".join(sorted(choices)), file=sys.stderr)


def parser() -> argparse.ArgumentParser:
    item = argparse.ArgumentParser(
        description="One-click auto-scan installer for Rapids Agent Memory Fabric")
    item.add_argument("--mode", choices=("auto", "real", "simulation"), default="auto")
    item.add_argument("--simulation", action="store_true", help=argparse.SUPPRESS)
    item.add_argument("--yes", action="store_true", help="accept the final plan without a prompt")
    item.add_argument("--dry-run", action="store_true", help="scan and validate without changing the host")
    item.add_argument("--profile", type=Path, help="site profile; secrets are not allowed in this JSON")
    item.add_argument("--secrets-file", type=Path,
                      help="0600 KEY=VALUE file for the database credentials and optional RMDP keys")
    item.add_argument("--ssd", action="append", type=Path,
                      help="already-mounted SSD directory; auto-scanned when omitted")
    item.add_argument("--replicas", type=int)
    item.add_argument("--jdbc-url", dest="jdbc_url")
    item.add_argument("--jdbc-driver-jar", type=Path)
    item.add_argument("--jdbc-driver-class")
    item.add_argument("--gpu-consumer", type=Path,
                      help="real GPU evidence provider executable; auto-scanned when omitted")
    item.add_argument("--prefix", type=Path)
    item.add_argument("--config", type=Path)
    item.add_argument("--install-root", type=Path)
    item.add_argument("--report", type=Path,
                      help="sanitized JSON report path; defaults to results/install")
    item.add_argument("--no-persist-secrets", action="store_true",
                      help="do not create root-only runtime.env; caller must inject secrets every run")
    item.add_argument("--no-schema-init", action="store_true")
    return item


def read_json(path: Path) -> dict[str, Any]:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except Exception as error:
        raise OneClickError(f"cannot read JSON profile {path}: {error}") from error
    if not isinstance(value, dict):
        raise OneClickError(f"profile must be a JSON object: {path}")
    if value.get("schema_version") not in {None, "rapids.agent-memory-site-profile/1.0"}:
        raise OneClickError("unsupported site profile schema_version")
    if value.get("mode", "auto") not in {"auto", "real", "simulation"}:
        raise OneClickError("site profile mode must be auto, real or simulation")
    encoded_keys = {str(key).lower() for key in _walk_keys(value)}
    forbidden = {"password", "jdbc_password", "rmdp_hmac_key", "rmdp_provider_hmac_key"}
    found = sorted(encoded_keys & forbidden)
    if found:
        raise OneClickError(
            "site profile must not contain secrets; use --secrets-file or environment: " + ", ".join(found))
    return value


def _walk_keys(value: Any) -> list[str]:
    keys: list[str] = []
    if isinstance(value, dict):
        for key, child in value.items():
            keys.append(str(key))
            keys.extend(_walk_keys(child))
    elif isinstance(value, list):
        for child in value:
            keys.extend(_walk_keys(child))
    return keys


def nested(value: dict[str, Any], *keys: str, default: Any = None) -> Any:
    current: Any = value
    for key in keys:
        if not isinstance(current, dict) or key not in current:
            return default
        current = current[key]
    return current


def find_profile(explicit: Path | None) -> Path | None:
    if explicit is not None:
        path = explicit.expanduser().resolve()
        if not path.is_file():
            raise OneClickError(f"site profile not found: {path}")
        return path
    candidates: list[Path] = []
    from_env = os.environ.get("AGENT_MEMORY_SITE_PROFILE", "").strip()
    if from_env:
        candidates.append(Path(from_env).expanduser())
    candidates.extend([
        Path("/etc/rapids-agent-memory/site-profile.json"),
        ROOT / "configs/site-profile.json",
    ])
    return next((path.resolve() for path in candidates if path.is_file()), None)


def read_secrets_file(path: Path) -> dict[str, str]:
    source = path.expanduser().resolve()
    if not source.is_file():
        raise OneClickError(f"secrets file not found: {source}")
    if source.stat().st_mode & 0o077:
        raise OneClickError(f"secrets file must be owner-only (chmod 600): {source}")
    result: dict[str, str] = {}
    for number, raw in enumerate(source.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("export "):
            line = line[7:].strip()
        if "=" not in line:
            raise OneClickError(f"invalid secrets line {number}: expected KEY=VALUE")
        key, value = line.split("=", 1)
        key = key.strip()
        value = value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in {"'", '"'}:
            value = value[1:-1]
        if key not in ALLOWED_SECRET_KEYS:
            raise OneClickError(f"unsupported key in secrets file: {key}")
        if not value or "\n" in value or "\x00" in value:
            raise OneClickError(f"empty or invalid value for {key}")
        result[key] = value
    return result


def split_paths(raw: str) -> list[str]:
    return [part.strip() for part in re.split(r"[,:;]", raw) if part.strip()]


def findmnt_all() -> list[dict[str, Any]]:
    if not shutil.which("findmnt"):
        return []
    completed = subprocess.run(
        ["findmnt", "-J", "-l", "-o", "TARGET,SOURCE,FSTYPE,OPTIONS"],
        capture_output=True, text=True)
    if completed.returncode:
        return []
    try:
        return list(json.loads(completed.stdout).get("filesystems", []))
    except Exception:
        return []


def safe_storage_candidates(items: list[dict[str, Any]]) -> list[StorageCandidate]:
    by_source: dict[str, StorageCandidate] = {}
    for item in items:
        target = str(item.get("target") or "")
        source = str(item.get("source") or "")
        fstype = str(item.get("fstype") or "").lower()
        options = set(str(item.get("options") or "").split(","))
        if not target.startswith("/") or target in SYSTEM_TARGETS or target.startswith(SYSTEM_PREFIXES):
            continue
        if fstype in REJECTED_FILESYSTEMS or "ro" in options:
            continue
        path = Path(target)
        if not path.is_dir() or not os.access(path, os.W_OK | os.X_OK):
            continue
        if not source.startswith("/dev/"):
            continue
        score = 0
        lower = (target + " " + source).lower()
        if "nvme" in lower:
            score += 100
        if any(token in lower for token in ("ssd", "/data", "/mnt")):
            score += 30
        if fstype in PERSISTENT_FILESYSTEMS:
            score += 20
        candidate = StorageCandidate(str(path.resolve()), source, fstype, score, "auto_scan")
        previous = by_source.get(source)
        if previous is None or candidate.score > previous.score:
            by_source[source] = candidate
    return sorted(by_source.values(), key=lambda value: (-value.score, value.path))


def inspect_explicit_storage(paths: list[str], simulation: bool) -> tuple[list[StorageCandidate], list[str]]:
    candidates: list[StorageCandidate] = []
    blockers: list[str] = []
    seen_paths: set[str] = set()
    seen_sources: set[str] = set()
    for value in paths:
        path = Path(value).expanduser().resolve()
        if str(path) in seen_paths:
            blockers.append(f"duplicate SSD path: {path}")
            continue
        seen_paths.add(str(path))
        if simulation:
            candidates.append(StorageCandidate(str(path), "SIMULATION", "simulation", 0, "explicit"))
            continue
        if not path.is_dir() or not os.access(path, os.W_OK | os.X_OK):
            blockers.append(f"SSD directory is missing or not writable: {path}")
            continue
        if not shutil.which("findmnt"):
            blockers.append("findmnt is required to prove mounted SSD safety")
            continue
        completed = subprocess.run(["findmnt", "-J", "-T", str(path)], capture_output=True, text=True)
        if completed.returncode:
            blockers.append(f"cannot resolve mounted filesystem for {path}")
            continue
        item = json.loads(completed.stdout).get("filesystems", [{}])[0]
        target = str(item.get("target") or "")
        source = str(item.get("source") or "")
        fstype = str(item.get("fstype") or "").lower()
        if target in SYSTEM_TARGETS or target.startswith(SYSTEM_PREFIXES):
            blockers.append(f"refusing root/system filesystem: {path}")
            continue
        if fstype in REJECTED_FILESYSTEMS:
            blockers.append(f"refusing non-persistent filesystem {fstype}: {path}")
            continue
        if source in seen_sources:
            blockers.append(f"SSD paths resolve to the same filesystem source: {source}")
            continue
        seen_sources.add(source)
        candidates.append(StorageCandidate(str(path), source, fstype, 200, "explicit"))
    return candidates, blockers


def executable(command: list[str]) -> bool:
    if not command:
        return False
    first = command[0]
    if "/" in first:
        path = Path(first).expanduser()
        return path.is_file() and os.access(path, os.X_OK)
    return shutil.which(first) is not None


def decoded_key_length(raw: str) -> int:
    candidate = raw.strip()
    if len(candidate) % 2 == 0:
        try:
            return len(bytes.fromhex(candidate))
        except ValueError:
            pass
    return len(candidate.encode("utf-8"))


def scan_gpu_command(args: argparse.Namespace, profile: dict[str, Any]) -> list[str]:
    if args.gpu_consumer:
        return [str(args.gpu_consumer.expanduser().resolve()), "--request", "{request}"]
    profile_command = nested(profile, "delivery", "external_command", default=[])
    if profile_command:
        if not isinstance(profile_command, list) or not all(isinstance(item, str) for item in profile_command):
            raise OneClickError("profile delivery.external_command must be a string array")
        return list(profile_command)
    env_command = os.environ.get("AGENT_MEMORY_GPU_CONSUMER", "").strip()
    if env_command:
        return [str(Path(env_command).expanduser().resolve()), "--request", "{request}"]
    installed_command = reuse_installed_value("delivery", "external_command")
    if isinstance(installed_command, list) and installed_command and all(
            isinstance(item, str) for item in installed_command):
        return list(installed_command)
    candidates = [
        Path("/usr/local/libexec/rapids-agent-memory/site-gpu-consumer"),
        Path("/opt/rapids-agent-memory-adapters/bin/site-gpu-consumer"),
        Path("/usr/local/bin/site-gpu-consumer"),
    ]
    found = next((path for path in candidates if path.is_file() and os.access(path, os.X_OK)), None)
    return [str(found), "--request", "{request}"] if found else []


def reuse_installed_value(*keys: str) -> Any:
    config = Path("/etc/rapids-agent-memory/config.json")
    if not config.is_file():
        return None
    try:
        return nested(json.loads(config.read_text(encoding="utf-8")), *keys)
    except Exception:
        return None


def build_plan(args: argparse.Namespace, profile: dict[str, Any], mode: str,
               runtime_env: dict[str, str]) -> tuple[InstallPlan, list[StorageCandidate]]:
    simulation = mode == "simulation"
    explicit_paths = [str(path) for path in (args.ssd or [])]
    if not explicit_paths and (not simulation or str(nested(profile, "mode", default="auto")) == "simulation"):
        configured = nested(profile, "storage", "paths", default=[])
        if configured and not isinstance(configured, list):
            raise OneClickError("profile storage.paths must be an array")
        explicit_paths = [str(value) for value in configured]
    if not explicit_paths and (not simulation or str(nested(profile, "mode", default="auto")) == "simulation"):
        explicit_paths = split_paths(os.environ.get("AGENT_MEMORY_SSD_PATHS", ""))
    if not explicit_paths and not simulation:
        ragssd_path = reuse_installed_value("object_store", "ragssd_config")
        if ragssd_path and Path(str(ragssd_path)).is_file():
            try:
                ragssd = json.loads(Path(str(ragssd_path)).read_text(encoding="utf-8"))
                explicit_paths = [str(Path(item["path"]).resolve().parents[1])
                                  for item in nested(ragssd, "array", "volumes", default=[])]
            except Exception:
                explicit_paths = []
    blockers: list[str] = []
    warnings: list[str] = []
    if explicit_paths:
        storage, storage_blockers = inspect_explicit_storage(explicit_paths, simulation)
        blockers.extend(storage_blockers)
    elif simulation:
        base = (args.install_root or Path("/tmp/rapids-agent-memory-one-click/host")).resolve().parent
        storage = [StorageCandidate(str(base / "ssd0"), "SIMULATION", "simulation", 0, "generated"),
                   StorageCandidate(str(base / "ssd1"), "SIMULATION", "simulation", 0, "generated")]
    else:
        storage = safe_storage_candidates(findmnt_all())
    ssds = [item.path for item in storage]
    configured_replicas = args.replicas
    if configured_replicas is None:
        configured_replicas = nested(profile, "storage", "replicas")
    replicas = int(configured_replicas) if configured_replicas is not None else min(2, len(ssds))
    if not ssds:
        blockers.append("no safe mounted SSD directory was found; set storage.paths or AGENT_MEMORY_SSD_PATHS")
    if replicas < 1 or replicas > len(ssds):
        blockers.append("replicas must be between 1 and the number of selected SSD filesystems")
    elif replicas == 1:
        warnings.append("single-volume mode has no RAGSSD replica redundancy")

    jdbc_url = args.jdbc_url or nested(profile, "jdbc", "jdbc_url") or \
        os.environ.get("RAPIDS_JDBC_URL") or reuse_installed_value("metadata", "jdbc", "url")
    driver_jar_value = args.jdbc_driver_jar or nested(profile, "jdbc", "driver_jar") or DEFAULT_JDBC_JAR
    driver_jar_candidate = Path(str(driver_jar_value)).expanduser()
    if not driver_jar_candidate.is_absolute() and (ROOT / driver_jar_candidate).is_file():
        driver_jar_candidate = ROOT / driver_jar_candidate
    driver_jar = driver_jar_candidate.resolve()
    driver_class = args.jdbc_driver_class or nested(profile, "jdbc", "driver_class") or DEFAULT_DRIVER_CLASS
    delivery_command = scan_gpu_command(args, profile)
    prefix = args.prefix or nested(profile, "installation", "prefix") or Path("/opt/rapids-agent-memory")
    config = args.config or nested(profile, "installation", "config") or Path("/etc/rapids-agent-memory/config.json")
    install_root = args.install_root or (Path("/tmp/rapids-agent-memory-one-click/host") if simulation else Path("/"))

    if mode == "real":
        if not jdbc_url or not str(jdbc_url).startswith("jdbc:se://"):
            blockers.append("JDBC metadata database URL is missing or is not jdbc:se://HOST:PORT")
        if not runtime_env.get("RAPIDS_JDBC_USER"):
            blockers.append("RAPIDS_JDBC_USER is missing from environment or owner-only secrets file")
        if not runtime_env.get("RAPIDS_JDBC_PASSWORD"):
            blockers.append("RAPIDS_JDBC_PASSWORD is missing from environment or owner-only secrets file")
        for key in ("RMDP_HMAC_KEY", "RMDP_PROVIDER_HMAC_KEY"):
            if runtime_env.get(key) and decoded_key_length(runtime_env[key]) < 32:
                blockers.append(f"{key} is present but contains fewer than 32 bytes")
        if args.no_persist_secrets and any(not runtime_env.get(key) for key in
                ("RMDP_HMAC_KEY", "RMDP_PROVIDER_HMAC_KEY")):
            blockers.append("--no-persist-secrets requires both RMDP keys from the external secret source")
        if runtime_env.get("RMDP_HMAC_KEY") and runtime_env.get("RMDP_PROVIDER_HMAC_KEY") and \
                runtime_env["RMDP_HMAC_KEY"] == runtime_env["RMDP_PROVIDER_HMAC_KEY"]:
            blockers.append("RMDP_HMAC_KEY and RMDP_PROVIDER_HMAC_KEY must be different")
        if not driver_jar.is_file():
            blockers.append(f"JDBC metadata database driver JAR not found: {driver_jar}")
        if not delivery_command or not executable(delivery_command):
            blockers.append("real site-gpu-consumer was not found or is not executable")
        if not shutil.which("javac") and not any(shutil.which(name) for name in ("apt-get", "dnf", "zypper")):
            blockers.append("JDK 17 javac is missing and no supported package manager is available")
        if args.install_root and Path(args.install_root).resolve() != Path("/"):
            blockers.append("real mode does not allow --install-root")
    plan = InstallPlan(
        mode=mode, ssds=ssds, replicas=replicas, jdbc_url=str(jdbc_url) if jdbc_url else None,
        jdbc_driver_jar=str(driver_jar), jdbc_driver_class=str(driver_class),
        delivery_command=delivery_command, prefix=str(prefix), config=str(config),
        install_root=str(Path(install_root).resolve()), persist_runtime_env=not args.no_persist_secrets,
        blockers=blockers, warnings=warnings,
    )
    return plan, storage


def prepare_runtime_env(base: dict[str, str], mode: str) -> tuple[dict[str, str], list[str]]:
    result = dict(base)
    generated: list[str] = []
    if mode == "real":
        for key in ("RMDP_HMAC_KEY", "RMDP_PROVIDER_HMAC_KEY"):
            if not result.get(key):
                result[key] = secrets.token_hex(32)
                generated.append(key)
        if result["RMDP_HMAC_KEY"] == result["RMDP_PROVIDER_HMAC_KEY"]:
            result["RMDP_PROVIDER_HMAC_KEY"] = secrets.token_hex(32)
            generated.append("RMDP_PROVIDER_HMAC_KEY_REPLACED_DUPLICATE")
    return result, generated


def write_report(path: Path, *, status: str, plan: InstallPlan | None,
                 storage: list[StorageCandidate], profile_path: Path | None,
                 prompts: int, generated_keys: list[str], result: dict[str, Any] | None = None,
                 error: str | None = None) -> None:
    target = path.expanduser().resolve()
    target.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        "schema_version": "rapids.agent-memory-one-click-install/1.0",
        "version": VERSION,
        "status": status,
        "plan": plan.sanitized() if plan else None,
        "scan": {"profile": str(profile_path) if profile_path else None,
                 "storage_candidates": [asdict(item) for item in storage]},
        "human_selection_count": prompts,
        "human_selection_limit": 3,
        "rmdp_keys": {"generated_names": generated_keys, "values_reported": False},
        "security": {"raw_devices_modified": False, "formatted": False, "mounted": False,
                     "silent_real_to_simulation_fallback": False,
                     "secrets_in_config_or_report": False},
        "acceptance_boundary": {
            "simulation_never_populates_actual_pages": True,
            "real_requires_jdbc_ragssd_and_external_gpu_provider": True,
        },
        "installer_result": result,
        "error": error,
    }
    target.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def parse_child_output(completed: subprocess.CompletedProcess[str]) -> dict[str, Any]:
    try:
        value = json.loads(completed.stdout)
        return value if isinstance(value, dict) else {"stdout_tail": completed.stdout[-1000:]}
    except Exception:
        return {"stdout_tail": completed.stdout[-1000:], "stderr_tail": completed.stderr[-1000:]}


def run_install(plan: InstallPlan, args: argparse.Namespace, runtime_env: dict[str, str]) -> subprocess.CompletedProcess[str]:
    for path in plan.ssds:
        if plan.mode == "simulation":
            Path(path).mkdir(parents=True, exist_ok=True)
    command = [sys.executable, str(ROOT / "tools/install.py")]
    if plan.mode == "simulation":
        command.extend(["--simulation", "--install-root", plan.install_root])
    for path in plan.ssds:
        command.extend(["--ssd", path])
    command.extend(["--replicas", str(plan.replicas), "--prefix", plan.prefix, "--config", plan.config])
    if plan.mode == "real":
        command.extend([
            "--jdbc-url", str(plan.jdbc_url),
            "--jdbc-driver-jar", plan.jdbc_driver_jar,
            "--jdbc-driver-class", plan.jdbc_driver_class,
            "--delivery-command-json", json.dumps(plan.delivery_command),
        ])
        if plan.persist_runtime_env:
            command.append("--persist-runtime-env")
        if args.no_schema_init:
            command.append("--no-schema-init")
    return subprocess.run(command, cwd=ROOT, capture_output=True, text=True, env=runtime_env)


def main(argv: list[str] | None = None) -> int:
    args = parser().parse_args(argv)
    report_path = args.report or ROOT / "results/install/one_click_install_report.json"
    budget = PromptBudget(3)
    plan: InstallPlan | None = None
    storage: list[StorageCandidate] = []
    profile_path: Path | None = None
    generated: list[str] = []
    try:
        profile_path = find_profile(args.profile)
        profile = read_json(profile_path) if profile_path else {}
        secrets_path = args.secrets_file
        if secrets_path is None:
            configured_secret = nested(profile, "secrets", "env_file")
            if configured_secret:
                candidate = Path(str(configured_secret)).expanduser()
                if not candidate.is_absolute() and profile_path is not None:
                    candidate = profile_path.parent / candidate
                secrets_path = candidate
        if secrets_path is None and Path("/etc/rapids-agent-memory/runtime.env").is_file():
            secrets_path = Path("/etc/rapids-agent-memory/runtime.env")
        runtime_env = dict(os.environ)
        if secrets_path:
            runtime_env.update(read_secrets_file(secrets_path))

        requested_mode = "simulation" if args.simulation else args.mode
        profile_mode = str(nested(profile, "mode", default="auto"))
        if requested_mode == "auto" and profile_mode in {"real", "simulation"}:
            requested_mode = profile_mode

        if requested_mode == "auto":
            real_plan, real_storage = build_plan(args, profile, "real", runtime_env)
            if not real_plan.blockers:
                mode = "real"
                plan, storage = real_plan, real_storage
            elif sys.stdin.isatty() and not args.yes:
                choice = budget.ask(
                    "The scan does not satisfy real mode. [R] real mode, showing what blocks it / [S] simulation for training / [Q] quit (default R): ",
                    {"R", "S", "Q"}, "R")
                if choice == "Q":
                    write_report(report_path, status="CANCELLED", plan=real_plan,
                                 storage=real_storage, profile_path=profile_path,
                                 prompts=budget.used, generated_keys=[])
                    return 4
                mode = "simulation" if choice == "S" else "real"
                plan, storage = build_plan(args, profile, mode, runtime_env)
            else:
                plan, storage = real_plan, real_storage
        else:
            plan, storage = build_plan(args, profile, requested_mode, runtime_env)

        if plan.blockers:
            write_report(report_path, status="BLOCKED", plan=plan, storage=storage,
                         profile_path=profile_path, prompts=budget.used, generated_keys=[])
            print(json.dumps({"status": "BLOCKED", "mode": plan.mode,
                              "blockers": plan.blockers, "report": str(report_path)},
                             ensure_ascii=False, indent=2))
            return 3
        if plan.mode == "real" and os.geteuid() != 0 and not args.dry_run:
            plan.blockers.append("real installation requires root; rerun the same command with sudo -E")
            write_report(report_path, status="BLOCKED", plan=plan, storage=storage,
                         profile_path=profile_path, prompts=budget.used, generated_keys=[])
            print(json.dumps({"status": "BLOCKED", "blockers": plan.blockers,
                              "report": str(report_path)}, ensure_ascii=False, indent=2))
            return 3

        print(json.dumps({"status": "PLAN_READY", "plan": plan.sanitized(),
                          "selection_limit": 3}, ensure_ascii=False, indent=2))
        if args.dry_run:
            write_report(report_path, status="DRY_RUN_READY", plan=plan, storage=storage,
                         profile_path=profile_path, prompts=budget.used, generated_keys=[])
            return 0
        if not args.yes:
            confirmation = budget.ask("Carry out the installation plan above? [Y/N] (default N): ", {"Y", "N"}, "N")
            if confirmation != "Y":
                write_report(report_path, status="CANCELLED", plan=plan, storage=storage,
                             profile_path=profile_path, prompts=budget.used, generated_keys=[])
                return 4

        runtime_env, generated = prepare_runtime_env(runtime_env, plan.mode)
        completed = run_install(plan, args, runtime_env)
        child = parse_child_output(completed)
        status = "INSTALLED" if completed.returncode == 0 else "INSTALL_FAILED"
        write_report(report_path, status=status, plan=plan, storage=storage,
                     profile_path=profile_path, prompts=budget.used,
                     generated_keys=generated, result=child,
                     error=None if completed.returncode == 0 else completed.stderr[-2000:])
        print(json.dumps({"status": status, "mode": plan.mode, "installer": child,
                          "human_selections": budget.used, "report": str(report_path)},
                         ensure_ascii=False, indent=2))
        return 0 if completed.returncode == 0 else 2
    except Exception as error:
        write_report(report_path, status="INSTALL_FAILED", plan=plan, storage=storage,
                     profile_path=profile_path, prompts=budget.used,
                     generated_keys=generated, error=str(error))
        print(json.dumps({"status": "INSTALL_FAILED", "error": str(error),
                          "report": str(report_path)}, ensure_ascii=False, indent=2))
        return 2


if __name__ == "__main__":
    raise SystemExit(main())

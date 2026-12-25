#!/usr/bin/env python3
from __future__ import annotations

import argparse
import fnmatch
import hashlib
import json
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ROOT_NAME = "Rapids_Agent_Memory_Fabric_Phase1_2_MVP_V0_8_0_WorkspaceIntegrated"
EXCLUDES = ("__pycache__/*", "*/__pycache__/*", "*.pyc", ".git/*", "MANIFEST.json",
            "results/simulation/runtime/*", "results/simulation/concurrency-runtime/*",
            "results/simulation/runtime-*/*", "results/simulation/concurrency-runtime-*/*",
            "results/actual/ragssd-real-*/*",
            "java/build/*", "outputs/*", "*.inspect.ndjson")


def excluded(relative: str) -> bool:
    return any(fnmatch.fnmatch(relative, pattern) for pattern in EXCLUDES)


def digest(path: Path) -> str:
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(chunk)
    return value.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(); parser.add_argument("--output", required=True)
    output = Path(parser.parse_args().output).resolve()
    files = [path for path in ROOT.rglob("*") if path.is_file() and
             not excluded(path.relative_to(ROOT).as_posix())]
    entries = [{"path": path.relative_to(ROOT).as_posix(), "bytes": path.stat().st_size,
                "sha256": digest(path)} for path in sorted(files)]
    manifest = {"package": ROOT_NAME, "version": "0.8.0", "package_kind": "CORE_INDEPENDENT_PLUS_OPTIONAL_CODER_KUBERNETES_MULTI_USER_WORKSPACE_INTEGRATION",
                "files": entries}
    manifest_path = ROOT / "MANIFEST.json"
    manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    files.append(manifest_path); output.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for path in sorted(files):
            archive.write(path, f"{ROOT_NAME}/{path.relative_to(ROOT).as_posix()}")
    checksum = digest(output)
    sidecar = output.with_name(output.name + ".sha256")
    sidecar.write_text(f"{checksum}  {output.name}\n", encoding="utf-8")
    print(json.dumps({"archive": str(output), "files": len(files), "bytes": output.stat().st_size,
                      "sha256": checksum, "sidecar": str(sidecar)}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

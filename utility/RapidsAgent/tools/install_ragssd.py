#!/usr/bin/env python3
from __future__ import annotations

import argparse
import json
import os
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main() -> int:
    parser = argparse.ArgumentParser(description="Install bundled RAGSSD real filesystem runtime")
    parser.add_argument("--install-root", default="/opt/ragssd")
    parser.add_argument("--volume", action="append", required=True,
                        help="already mounted SSD directory; repeat for multiple physical SSDs")
    parser.add_argument("--replicas", type=int, default=1)
    args = parser.parse_args()
    root = Path(args.install_root).resolve(); volumes = [Path(item).resolve() for item in args.volume]
    if args.replicas < 1 or args.replicas > len(volumes):
        raise SystemExit("replicas must be between 1 and the number of volumes")
    for path in volumes:
        if not path.is_dir(): raise SystemExit(f"volume is not an existing mounted directory: {path}")
    if len({os.stat(path).st_dev for path in volumes}) != len(volumes):
        raise SystemExit("each --volume must be on a distinct mounted filesystem")
    library = root / "lib"; config_dir = root / "etc"; bin_dir = root / "bin"
    library.mkdir(parents=True, exist_ok=True); config_dir.mkdir(parents=True, exist_ok=True)
    bin_dir.mkdir(parents=True, exist_ok=True)
    shutil.copytree(ROOT / "ragssd", library / "ragssd", dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
    config = {
        "schema_version": "ragssd.config/1.0", "execution": {"mode": "real"},
        "metadata": {"root": str(volumes[0] / ".ragssd/metadata"), "shards": 256,
                     "connection_cache": 64, "sqlite_sync": "FULL"},
        "array": {"volumes": [{"id": f"ssd{i}", "path": str(path / ".ragssd/data"),
                                "enabled": True, "weight": 100} for i, path in enumerate(volumes)],
                  "replicas": args.replicas, "pack_size_bytes": 1 << 30,
                  "alignment_bytes": 4096, "stripe_threshold_bytes": 8 << 20,
                  "stripe_size_bytes": 1 << 20, "fsync_data": True},
        "prefetch": {"io_workers": max(8, len(volumes) * 8)},
        "gpu": {"provider": "host_only", "external_command": [], "require_consume_ack": True},
        "evidence": {"root": str(volumes[0] / ".ragssd/evidence")},
    }
    for path in [Path(config["metadata"]["root"]), Path(config["evidence"]["root"]),
                 *(Path(item["path"]) for item in config["array"]["volumes"])]:
        path.mkdir(parents=True, exist_ok=True)
    config_path = config_dir / "ragssd.json"
    config_path.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
    wrapper = bin_dir / "ragssdctl"
    wrapper.write_text("#!/usr/bin/env bash\nset -euo pipefail\n" +
                       f"PYTHONPATH='{library}' exec python3 -m ragssd --config '{config_path}' \"$@\"\n",
                       encoding="utf-8"); wrapper.chmod(0o755)
    completed = os.system(f"'{wrapper}' health >/dev/null")
    if completed != 0: raise SystemExit("RAGSSD real health probe failed")
    print(json.dumps({"status": "RAGSSD_REAL_INSTALLED", "config": str(config_path),
                      "command": str(wrapper), "raw_devices_modified": False}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

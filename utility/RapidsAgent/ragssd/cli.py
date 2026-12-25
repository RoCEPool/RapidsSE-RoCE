from __future__ import annotations

import argparse
import json
import os
import sys
import time
from pathlib import Path
from typing import Any

from .config import load_config
from .filesystem import ObjectFileSystem
from .prefetch import ContextPrefetchEngine
from .scale import capacity_model


def emit(payload: Any) -> None:
    print(json.dumps(payload, ensure_ascii=False, indent=2))


def parser() -> argparse.ArgumentParser:
    root = argparse.ArgumentParser(prog="ragssdctl", description="RAGSSD ObjectFS control utility")
    root.add_argument("--config", required=True, help="absolute or relative JSON config path")
    commands = root.add_subparsers(dest="command", required=True)
    commands.add_parser("init")
    commands.add_parser("health")
    mkdir = commands.add_parser("mkdir"); mkdir.add_argument("path"); mkdir.add_argument("-p", action="store_true")
    put = commands.add_parser("put"); put.add_argument("source"); put.add_argument("destination")
    get = commands.add_parser("get"); get.add_argument("source"); get.add_argument("destination")
    listing = commands.add_parser("ls"); listing.add_argument("path", nargs="?", default="/")
    status = commands.add_parser("stat"); status.add_argument("path")
    remove = commands.add_parser("rm"); remove.add_argument("path"); remove.add_argument("--directory", action="store_true")
    move = commands.add_parser("mv"); move.add_argument("source"); move.add_argument("destination")
    offline = commands.add_parser("volume-offline"); offline.add_argument("volume_id")
    online = commands.add_parser("volume-online"); online.add_argument("volume_id")
    prefetch = commands.add_parser("prefetch")
    prefetch.add_argument("--context", required=True); prefetch.add_argument("--trace")
    prefetch.add_argument("--object", action="append", required=True, dest="objects")
    prefetch.add_argument("--target-gpu", required=True); prefetch.add_argument("--deadline-ms", type=float, default=5000)
    verify = commands.add_parser("verify-closure")
    verify.add_argument("--context", required=True); verify.add_argument("--trace", required=True)
    verify.add_argument("--object-id", action="append", required=True, dest="object_ids")
    ack = commands.add_parser("consume-ack")
    for name in ("context", "trace", "object_id", "gpu_uuid", "hbm_allocation_id", "consumer_evidence"):
        ack.add_argument("--" + name.replace("_", "-"), required=True)
    ack.add_argument("--bytes", type=int, required=True, dest="byte_count")
    ack.add_argument("--consumer-pid", type=int, required=True)
    ack.add_argument("--counter-start", type=int, required=True)
    ack.add_argument("--counter-end", type=int, required=True)
    scale = commands.add_parser("capacity-model")
    scale.add_argument("--objects", type=int, default=100_000_000)
    scale.add_argument("--average-object-bytes", type=int, default=64 * 1024)
    mount = commands.add_parser("mount"); mount.add_argument("mountpoint"); mount.add_argument("--foreground", action="store_true")
    return root


def main(argv: list[str] | None = None) -> int:
    args = parser().parse_args(argv)
    config = load_config(args.config)
    if args.command == "capacity-model":
        emit(capacity_model(args.objects, config.metadata_shards, args.average_object_bytes,
                            config.replicas, config.stripe_size_bytes))
        return 0
    if args.command == "mount":
        from .fuse_mount import mount
        mount(config, args.mountpoint, foreground=args.foreground)
        return 0
    with ObjectFileSystem(config) as filesystem:
        if args.command in {"volume-offline", "volume-online"}:
            filesystem.array.mark_offline(args.volume_id, args.command == "volume-offline")
            emit(filesystem.health())
        elif args.command in {"init", "health"}:
            emit(filesystem.health())
        elif args.command == "mkdir":
            emit(filesystem.inode_stat(filesystem.mkdir(args.path, parents=args.p)))
        elif args.command == "put":
            emit(filesystem.inode_stat(filesystem.write_from_file(args.destination, args.source)))
        elif args.command == "get":
            Path(args.destination).write_bytes(filesystem.read(args.source))
            emit({"status": "OK", "source": args.source, "destination": str(Path(args.destination).resolve())})
        elif args.command == "ls":
            emit(filesystem.listdir(args.path))
        elif args.command == "stat":
            emit(filesystem.stat(args.path))
        elif args.command == "rm":
            filesystem.rmdir(args.path) if args.directory else filesystem.unlink(args.path)
            emit({"status": "OK", "removed": args.path})
        elif args.command == "mv":
            filesystem.rename(args.source, args.destination)
            emit({"status": "OK", "source": args.source, "destination": args.destination})
        elif args.command == "prefetch":
            engine = ContextPrefetchEngine(config, filesystem)
            deadline = time.time_ns() + int(args.deadline_ms * 1_000_000)
            emit(engine.prefetch(args.objects, args.context, args.target_gpu, deadline, args.trace))
        elif args.command == "verify-closure":
            emit(ContextPrefetchEngine(config, filesystem).verify(args.context, args.trace, args.object_ids))
        elif args.command == "consume-ack":
            engine = ContextPrefetchEngine(config, filesystem)
            emit(engine.consume_ack(args.context, args.trace, args.object_id, args.gpu_uuid,
                                    args.hbm_allocation_id, args.byte_count, args.consumer_evidence,
                                    args.consumer_pid, args.counter_start, args.counter_end))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

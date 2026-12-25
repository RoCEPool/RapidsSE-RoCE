from __future__ import annotations

import argparse
import json
import time
from pathlib import Path
from typing import Any

from .service import AgentMemoryService, IdentityScope


def emit(value: Any) -> None:
    print(json.dumps(value, ensure_ascii=False, indent=2))


def vector(path: str) -> list[float]:
    value = json.loads(Path(path).read_text(encoding="utf-8"))
    if not isinstance(value, list):
        raise ValueError("vector JSON must be an array")
    return [float(item) for item in value]


def parser() -> argparse.ArgumentParser:
    root = argparse.ArgumentParser(prog="amctl", description="Rapids Agent Memory Fabric control utility")
    root.add_argument("--config", required=True)
    root.add_argument("--tenant"); root.add_argument("--user"); root.add_argument("--agent")
    root.add_argument("--space", default="default")
    commands = root.add_subparsers(dest="command", required=True)
    commands.add_parser("init"); commands.add_parser("health"); commands.add_parser("recover")
    instance = commands.add_parser("create-instance")
    instance.add_argument("--retention-seconds", type=int, default=365 * 86400)
    put = commands.add_parser("put-memory")
    content = put.add_mutually_exclusive_group(required=True)
    content.add_argument("--text"); content.add_argument("--file")
    put.add_argument("--vector", required=True); put.add_argument("--memory-type", default="semantic")
    put.add_argument("--priority", type=int, default=1); put.add_argument("--tokens", type=int)
    put.add_argument("--importance", type=float, default=1.0); put.add_argument("--session")
    put.add_argument("--context"); put.add_argument("--ttl-seconds", type=int)
    get = commands.add_parser("get-memory"); get.add_argument("memory_id")
    delete = commands.add_parser("delete-memory"); delete.add_argument("memory_id")
    purge = commands.add_parser("purge-expired")
    context = commands.add_parser("build-context")
    context.add_argument("--query-vector", required=True); context.add_argument("--request", required=True)
    context.add_argument("--deadline-ms", type=float, default=5000); context.add_argument("--token-budget", type=int)
    context.add_argument("--target-gpu"); context.add_argument("--context-id"); context.add_argument("--prompt", default="")
    context.add_argument("--model-id", default="unknown-model"); context.add_argument("--prefix-kv-id")
    load = commands.add_parser("load-context"); load.add_argument("context_id")
    put_kv = commands.add_parser("put-prefix-kv")
    put_kv.add_argument("--context-id", required=True); put_kv.add_argument("--model-id", required=True)
    put_kv.add_argument("--prefix-hash", required=True); put_kv.add_argument("--file", required=True)
    put_kv.add_argument("--ttl-seconds", type=int)
    get_kv = commands.add_parser("get-prefix-kv"); get_kv.add_argument("kv_id")
    enqueue = commands.add_parser("enqueue-delivery"); enqueue.add_argument("context_id")
    enqueue.add_argument("--target-gpu", required=True); enqueue.add_argument("--priority", type=int, default=1)
    commands.add_parser("process-delivery")
    verify = commands.add_parser("verify-closure"); verify.add_argument("context_id"); verify.add_argument("job_id")
    return root


def scope_from(args: argparse.Namespace) -> IdentityScope:
    missing = [name for name in ("tenant", "user", "agent") if not getattr(args, name)]
    if missing:
        raise ValueError("identity scope is required: --tenant --user --agent")
    return IdentityScope(args.tenant, args.user, args.agent, args.space)


def main(argv: list[str] | None = None) -> int:
    args = parser().parse_args(argv)
    with AgentMemoryService(args.config) as service:
        if args.command in {"init", "health"}:
            emit(service.health()); return 0
        if args.command == "recover":
            emit(service.recover_preparing()); return 0
        scope = scope_from(args)
        if args.command == "create-instance":
            emit(service.create_instance(scope, args.retention_seconds))
        elif args.command == "put-memory":
            text = args.text if args.text is not None else Path(args.file).read_text(encoding="utf-8")
            emit(service.put_memory(scope, text, vector(args.vector), memory_type=args.memory_type,
                                    priority=args.priority, token_count=args.tokens,
                                    importance_score=args.importance, session_id=args.session,
                                    context_id=args.context, ttl_seconds=args.ttl_seconds))
        elif args.command == "get-memory":
            emit(service.get_memory(scope, args.memory_id))
        elif args.command == "delete-memory":
            emit(service.delete_memory(scope, args.memory_id))
        elif args.command == "purge-expired":
            emit(service.purge_expired(scope))
        elif args.command == "build-context":
            emit(service.build_context_pack(scope, vector(args.query_vector), request_id=args.request,
                                            deadline_ns=time.time_ns() + int(args.deadline_ms * 1_000_000),
                                            token_budget=args.token_budget, target_gpu=args.target_gpu,
                                            context_id=args.context_id, prompt=args.prompt,
                                            model_id=args.model_id, prefix_kv_id=args.prefix_kv_id))
        elif args.command == "load-context":
            emit(service.load_context_pack(scope, args.context_id))
        elif args.command == "put-prefix-kv":
            emit(service.put_prefix_kv(scope, args.context_id, args.model_id, args.prefix_hash,
                                       Path(args.file).read_bytes(), args.ttl_seconds))
        elif args.command == "get-prefix-kv":
            result = service.get_prefix_kv(scope, args.kv_id)
            emit({"metadata": result["metadata"], "payload_bytes": len(result["payload"])})
        elif args.command == "enqueue-delivery":
            emit(service.enqueue_delivery(scope, args.context_id, target_gpu=args.target_gpu,
                                          priority=args.priority))
        elif args.command == "process-delivery":
            emit(service.process_delivery_queue())
        elif args.command == "verify-closure":
            emit(service.verify_consumption_closure(scope, args.context_id, args.job_id))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

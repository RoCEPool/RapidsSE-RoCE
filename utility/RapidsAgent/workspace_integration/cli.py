from __future__ import annotations

import argparse
import json

from .config import load_workspace_config
from .identity import IdentityChain
from .kubernetes import canonical_bundle
from .orchestrator import WorkspaceOrchestrator


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(prog="ramf-workspacectl")
    parser.add_argument("--config", required=True)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("probe")
    render = sub.add_parser("render-policy")
    provision = sub.add_parser("provision")
    for item in (render, provision):
        item.add_argument("--tenant", required=True); item.add_argument("--user", required=True)
        item.add_argument("--agent", required=True); item.add_argument("--memory", required=True)
    provision.add_argument("--profile")
    args = parser.parse_args(argv); config = load_workspace_config(args.config)
    if args.command == "probe": result = WorkspaceOrchestrator(config).probe()
    else:
        identity = IdentityChain(args.tenant, args.user, args.agent, args.memory)
        if args.command == "render-policy":
            print(canonical_bundle(config, identity), end=""); return 0
        result = WorkspaceOrchestrator(config).provision(identity, args.profile)
    print(json.dumps(result, ensure_ascii=False, indent=2)); return 0


if __name__ == "__main__": raise SystemExit(main())

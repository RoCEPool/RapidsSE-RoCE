#!/usr/bin/env python3
from __future__ import annotations
import argparse, json, sys, time
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from workspace_integration.config import load_workspace_config
from workspace_integration.identity import IdentityChain
from workspace_integration.orchestrator import WorkspaceOrchestrator

def main() -> int:
    p=argparse.ArgumentParser(); p.add_argument("--config",default="configs/workspace-integration.simulation.json")
    p.add_argument("--output",default="results/simulation/workspace_integration_acceptance.json")
    a=p.parse_args(); engine=WorkspaceOrchestrator(load_workspace_config(a.config)); start=time.time_ns(); cases=[]
    for user in range(1,21):
        for agent in range(1,3):
            ident=IdentityChain("factory-a",f"user-{user:02d}",f"agent-{agent}",f"memory-{user:02d}")
            item=engine.provision(ident,"manufacturing-dev")
            cases.append({"user_id":ident.user_id,"agent_id":ident.agent_id,"workspace_id":item["workspace_id"],"binding_id":item["binding_id"],"status":item["status"]})
    passed=len({x["workspace_id"] for x in cases})==len({x["binding_id"] for x in cases})==40
    report={"schema_version":"rapids.workspace-acceptance/1.0","execution_mode":"simulation","users":20,"agents":40,"cases":cases,"status":"SIMULATION_PASS" if passed else "FAIL","wall_clock_ns":time.time_ns()-start,"limitations":["Coder API not contacted","Kubernetes objects rendered but not applied","Core/GPU real acceptance remains separate"]}
    out=Path(a.output); out.parent.mkdir(parents=True,exist_ok=True); out.write_text(json.dumps(report,ensure_ascii=False,indent=2)+"\n")
    print(json.dumps({"output":str(out),"status":report["status"],"cases":len(cases)},indent=2)); return 0 if passed else 1
if __name__=="__main__": raise SystemExit(main())

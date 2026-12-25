# Multi-user agent workspace integration (V0.8.0)

## Module boundary

The package holds two modules that can be installed independently:

1. **Rapids Agent Memory Fabric Core**: `agent_memory/`, `ragssd/`, metadata database, context packs, deadlines, prefix KV and GPU consumption receipts.
2. **Rapids Multi-user Agent Workspace**: `workspace_integration/`, `workspace-kit/`, for Coder workspaces, Kubernetes isolation policies and the workspace lifecycle.

They connect only through the protocol `rapids.agent-runtime-gateway/1.0`. The core imports no Coder/Kubernetes code; the workspace imports no internal module of the core. Without `workspace_integration` the core's CLI, config and RMDP Secure E2E behave as before.

## Running chain

```text
VS Code / JupyterLab / Web Terminal
              │
          Coder Workspace
              │ Workspace Provisioning Contract
              ▼
Workspace Integration ─ Agent Runtime Gateway ─ Memory Fabric Core
              │                                  │
      Kubernetes Policy              metadata database + VectorFS/RAGSSD
              │                                  │
   CPU/memory/storage quota        context/deadline/KV/GPU receipts
```

Creation fails closed: Coder and the runtime gateway must both be READY. If Coder created the workspace but the memory instance could not be bound, the workspace is deleted at once, so no environment without a data identity remains. Before a workspace is deleted its runtime binding is revoked.

## Simulated check

```bash
python -m unittest tests.test_workspace_integration -v
python tools/run_workspace_integration_simulation.py
python -m workspace_integration --config configs/workspace-integration.simulation.json probe
```

It creates 20 users with 2 agents each, 40 logical workspaces/bindings. The output is marked `SIMULATION_PASS` and is no real PASS for Coder, Kubernetes, the metadata database, VectorFS or a GPU.

## Real deployment

1. Deploy Coder and Kubernetes and start from `workspace-kit/coder-template/main.tf`; pin image and module versions before production.
2. Copy `configs/workspace-integration.real.template.json` and fill in the Coder URL, template ID and runtime gateway URL.
3. Start the gateway on the core node:

```bash
export RAMF_RUNTIME_TOKEN='a random secret of at least 24 characters'
ramf-runtime-gateway --config /etc/ramf/agent-memory.json \
  --listen 0.0.0.0 --port 8787 --state /var/lib/ramf/workspace-bindings.json
```

4. On the workspace control node set the same runtime token and the token of a Coder service account:

```bash
export RAMF_RUNTIME_TOKEN='the same secret as on the core'
export CODER_SESSION_TOKEN='Coder service account token'
ramf-workspacectl --config /etc/ramf/workspace.json probe
```

5. Render the isolation policy and let an administrator or GitOps review and apply it:

```bash
ramf-workspacectl --config /etc/ramf/workspace.json render-policy \
  --tenant factory-a --user user-01 --agent quality-agent --memory memory-main
```

6. Create a workspace:

```bash
ramf-workspacectl --config /etc/ramf/workspace.json provision \
  --tenant factory-a --user user-01 --agent quality-agent --memory memory-main \
  --profile manufacturing-dev
```

## Mandatory safety rules

- The identity chain is `TenantID/UserID/AgentID/MemoryID`; inference adds `ContextID`.
- The gateway verifies the memory instance with the exact scope; a workspace cannot claim another user's memory.
- Kubernetes uses a default-deny NetworkPolicy, with allow-lists added per site for Coder, gateway, VectorFS and metadata database.
- Service accounts do not mount tokens automatically; credentials must not be written to configs, images or evidence.
- After a restart the core restores bindings from an atomic state file; a damaged state blocks.
- Sharing Qwen3 weights does not share private contexts or prefix KV; the core still decides on KV reuse.

## Real acceptance with 20 users / 40 agents

Check 40 real workspaces/bindings; zero cross-user escapes over SQL, vector, object, memory, context and KV; evidence of pods becoming ready, stopping and being deleted; ResourceQuota and NetworkPolicy in effect; deadline, cancellation and retry with 128K to 1M contexts; and vLLM counters, real output tokens, wall-clock, HBM evidence and GPU consumption receipts.

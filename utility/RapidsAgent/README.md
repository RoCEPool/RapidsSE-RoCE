# RapidsAgent 0.9.4

Observability for multi-agent runs, stored in RapidsSE-RoCE. Each agent run on Kubernetes carries
a marker (tenant, user, agent, run id, pod, namespace); its events go into one RapidsSE table over
JDBC, and dashboards, an MCP server and a model bridge read them back, each user isolated from the
others.

| Guide | Covers |
|---|---|
| [FLEET.md](FLEET.md) | The 50-user x 5-agent dashboard: how to run it, isolation, measured results |
| [MODELS.md](MODELS.md) | The model gateway that records every model call (tokens, latency); the MCP server and model bridge |
| [START_HERE.md](START_HERE.md) | Connecting to a real RapidsSE node, writing events from an agent, the single-user view |
| [RELEASE_NOTES.md](RELEASE_NOTES.md) | What changed in each version |
| [sejdbc/README.md](sejdbc/README.md) | The bundled RapidsSE JDBC driver, with source |

```bash
bash fleet.sh demo --admin          # dashboard with demo data at http://127.0.0.1:8792 , model calls at /llm
python3 -m unittest discover        # tests; Python 3.10+, JDK 17+ for JDBC
```

The rest of this page describes the memory fabric this package grew out of (Phase 1+2, V0.8.0). It
runs in simulation only; the observability path above does not need it.

# Rapids Agent Memory Fabric, Phase 1+2 MVP

A persistent-memory foundation for user agents, combining a metadata database with RAGSSD ObjectFS
on SSDs only. The metadata database holds just the SQL/JDBC control and state plane; memory content,
1536-dimension embeddings, vector objects and context packs are stored in RAGSSD. Phase 1+2
deliberately does **not** use Rapids VectorDB: Python builds the Top-k=32 context pack with an
identity-filtered cosine scan.

V0.8.0 added an optional Coder/Kubernetes multi-user workspace plane. It is a separate module
and changes nothing in the core while it is off; see `docs/MULTI_USER_WORKSPACE_INTEGRATION.md`.

## What is implemented

- One logical memory instance per `tenant_id + user_id + agent_id + memory_space_id`; SQL, vector,
  ObjectFS and prefix KV all use these four as the isolation key.
- Five long-term memory types: `episodic/semantic/procedural/preference/tool_state`.
- Standard SQL schema, parameterised SQL examples, a Java 17 JDBC bridge and a direct Java example.
- The Python interface `AgentMemoryService` and the CLI `amctl`.
- Content, vectors and context packs written to append-only object packs over several SSDs.
- Binary 1536-dimension vectors and cosine Top-k=32 search in Python.
- P0 to P3, token budget, deadline, and a degraded state when a required memory was missed.
- PREPARING→COMMITTED transaction states, outbox, resumption and clean-up of partial objects.
- User quota, TTL, tombstones, synchronous object deletion, hashed identity paths.
- Simulated and real evidence in separate directories; real mode cannot use SQLite.
- Crash recovery verifies `MemoryID + content ObjectID + VectorID` item by item; a half-written
  transaction isolates only its own object.
- A context pack carries vector results, prompt objects, history memory, prefix KV and the inference
  request together.
- The deadline queue runs `READY → FILLING → IN_FLIGHT → CONSUMED/REUSABLE`, ordered by deadline,
  P0 to P3 and queue sequence.
- The delivery provider reports SSD read, DRAM buffer, HBM allocation, GPU UUID and a vLLM-counter
  consumption receipt.
- A failing node is retried within a budget; when that is used up the job is isolated and later jobs
  go on. No performance threshold ends the whole flow.
- Concurrency-boundary replay: 100 online users, 20 concurrent, 2 agents each, 128K to 1M contexts.
- Context token limit, byte limits for prompt and KV, concurrent quota reservation and queue capacity
  are all checked before a write and fail closed.
- RAGSSD creates directories and files along the parent inode chain; the physical EOF of a pack and
  its SQLite logical_size must agree, and a failure rolls both back.
- Real mode requires both providers, `jdbc + ragssd`. Startup, memory, KV, context, deadline and GPU
  delivery keep probing them; losing one enters `DEPENDENCY_BLOCKED`, its return records
  `DEPENDENCY_RECOVERED` and work goes on.
- SEFS has an ObjectStore provider interface of the same rank but is `RESERVED_NOT_AVAILABLE` and
  cannot stand in for RAGSSD.
- The full RAGSSD source, FUSE adapter, `ragssdctl`, real-mode installer and non-simulated acceptance
  tools are included.
- RMDP issues a closure ticket per context, seals manifest and pack, and proves the path metadata
  database→RAGSSD→SSD→DRAM→HBM→GPU→database receipt with a signed 8-stage hash chain.
- A ClosureID binds to one delivery job and one target GPU; cross-scope use, replay, wrong order,
  expiry, checksum/vLLM errors and simulation posing as real all fail closed.
- A real GPU provider must sign the one-time challenge and the consumption evidence with its own
  `RMDP_PROVIDER_HMAC_KEY`; if the GPU consumed but the database was not closed, the closure is
  recovered without a second delivery.
- `install.sh` scans automatically: it reuses a site profile or an existing config, finds JDBC, Java,
  safe SSDs and the GPU provider, and asks at most three one-character questions.
- The installer never touches raw disks. With real dependencies missing it prints `BLOCKED` and a
  redacted report; it never falls back to simulation silently.
- A real installation can write run credentials to a root-only `runtime.env` (0600), which `amctl`
  loads through an allow-list. Missing RMDP keys are generated as two different 256-bit keys; values
  never go into the config, state or reports.

## Architecture boundary

```text
Python Agent / RAG Application
             │ IdentityScope + query vector + deadline
             ▼
      AgentMemoryService
       ├── metadata database, SQL/JDBC: identity, permission, state, path, ObjectID, outbox
       └── RAGSSD SSD array: content, embeddings, context packs
                         │
                         ▼
    Deadline Queue → SSD → DRAM → HBM → GPU Consume Receipt
```

Simulation mode exercises the whole state machine, but its receipts are always marked
`SIMULATION_ONLY_NOT_REAL_GPU_EVIDENCE`. Real mode needs the `external_gpu_evidence` provider and
closes only on raw GPU/HBM/vLLM evidence. A closed loop is a functional result, not a performance
gain: throughput, TTFT, overlap and stall need end-to-end data from the site.

Real mode accepts only `JDBC metadata database + RAGSSD`. A missing setting, a disguised provider
name, a failed database probe, fewer RAGSSD volumes than replicas or an unreachable root inode all
fail closed: no new object, context or delivery job, and no real PASS. Simulation is fixed to
`sqlite_simulation + ragssd_simulation`, and the two cannot be exchanged.

## Quick simulation

```bash
python3 -m unittest discover -s tests -v
python3 tools/run_simulation.py
python3 tools/run_concurrency_boundary_simulation.py
python3 tools/run_rmdp_protocol_acceptance.py
python3 tools/validate_mvp.py
```

`validate_mvp.py` runs everything in simulation and connects to no database. A temporary installation
without any question:

```bash
./install.sh --mode simulation --yes --install-root /tmp/am-host
```

Simulation uses SQLite in place of the metadata database and verifies only control-plane semantics.
The concurrency report is `results/simulation/concurrency_boundary_report.json`;
`results/actual/actual_acceptance_NOT_RUN.json` stays blank. In the concurrency scenario one logical
token is one UTF-8 byte: it verifies context, object and isolation boundaries, not the tokenizer, KV
tensors or HBM capacity of a real Qwen3-70B.

## Real-mode RAGSSD acceptance (no simulation)

```bash
python3 tools/run_ragssd_real_acceptance.py
python3 tools/validate_release_real.py
```

Uses `execution.mode=real` only: real writes, reads, fsync, pack EOF, concurrent objects and restart
recovery. The report records the block device and file system found. Without `/dev/fuse`, several
physical SSDs or a JDBC metadata database those items must stay `BLOCKED`; see
`docs/RAGSSD_REAL_DEPLOYMENT.md`.

## Installation

Site facts come from `--profile`, `--secrets-file`, environment variables and an existing config; SSDs
and Java are found by scanning. With configuration and credentials in place:

```bash
sudo -E ./install.sh --yes \
  --profile /etc/rapids-agent-memory/site-profile.json \
  --secrets-file /run/secrets/rapids-agent-memory.env
```

`sudo -E ./install.sh` alone asks at most three times, usually twice (real/simulation/quit, then
confirm). The scan always runs first; missing real dependencies produce
`results/install/one_click_install_report.json` and `BLOCKED`. Templates:
`configs/one-click-site-profile.example.json` (never put a password or RMDP key in it) and
`configs/one-click-secrets.example.env` (copy it outside the package, mode 0600). Add
`--mode real --dry-run` to check without writing to the host. `install-advanced.sh` keeps the
parameter-by-parameter entry. Details: `docs/DEPLOYMENT_GUIDE.md`.

The installer accepts only mounted SSD directories; it does not partition, format, erase or mount raw
devices. RMDP protects identity, order, integrity and endpoint receipts, not the confidentiality of
memory content: across hosts, use TLS/mTLS and inject both keys from a secret manager. See
`docs/RMDP_SECURE_E2E_PROTOCOL.md`.

## Python interface

```python
import time
from agent_memory import AgentMemoryService
from agent_memory.service import IdentityScope

scope = IdentityScope("tenant-a", "user-001", "assistant", "personal")
vector = [1.0] + [0.0] * 1535

with AgentMemoryService("/etc/rapids-agent-memory/config.json") as memory:
    memory.create_instance(scope)
    item = memory.put_memory(
        scope,
        "The user wants short answers with the conclusion first",
        vector,
        memory_type="preference",
        priority=0,
        token_count=16,
    )
    kv = memory.put_prefix_kv(
        scope, "context-001", "qwen-27b", "prefix-sha256", b"site-produced-prefix-kv"
    )
    pack = memory.build_context_pack(
        scope,
        vector,
        request_id="request-001",
        deadline_ns=time.time_ns() + 5_000_000_000,
        token_budget=4096,
        target_gpu="GPU-UUID",
        context_id="context-001",
        prompt="Answer with the user's past preferences in mind",
        model_id="qwen-27b",
        prefix_kv_id=kv["kv_id"],
    )
    job = memory.enqueue_delivery(scope, pack["context_id"], target_gpu="GPU-UUID", priority=0)
    memory.process_delivery_queue()
    closure = memory.verify_consumption_closure(scope, pack["context_id"], job["job_id"])
```

## CLI

```bash
amctl --tenant tenant-a --user user-001 --agent assistant --space personal create-instance

amctl --tenant tenant-a --user user-001 --agent assistant --space personal \
  put-memory --text 'The user prefers short answers' --vector embedding-1536.json \
  --memory-type preference --priority 0 --tokens 16

amctl --tenant tenant-a --user user-001 --agent assistant --space personal \
  build-context --query-vector query-1536.json --request request-001 \
  --deadline-ms 50 --token-budget 4096
```

## Limits

- The Python vector scan suits Phase 1+2 functional checks and a controlled size per user; it is not
  an ANN engine for hundreds of millions of vectors. `max_memories_per_scan` defaults to 10,000.
- The SQL files use standard parameterised SQL. Where a site's database differs in types or DDL,
  change the schema profile, not the memory core.
- The memory service's real mode has never connected to a real database; the platform was verified in
  simulation. Its SQL uses UPDATE and DELETE, which RapidsSE does not have. Writing and reading
  observation events **is** verified on a real RapidsSE-RoCE node, see `FLEET.md`.
- `results/simulation` proves simulated function only; `results/actual` stays `NOT_RUN` and must not be
  filled in by the simulation.
- A real consumer must return raw SSD→DRAM→HBM→GPU evidence as in
  `docs/GPU_DELIVERY_PROVIDER_PROTOCOL.md`; any missing part fails closed.
- The pack fragments of one object are committed in logical order; write throughput is not optimised.

The V0.7/V0.8 manuals (Word) and Excel acceptance reports exist in Chinese only and are not in this
repository.

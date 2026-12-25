# Phase 1+2 acceptance

## Phase 1, single user

- Fixed 1536-dimension vectors and Top-k=32.
- Five memory types written, read, expired by TTL and deleted.
- Context packs built by P0 to P3, similarity, token budget and deadline.
- MemoryID, content ObjectID, vector ObjectID, ContextID and pack ObjectID traceable.
- Memories and context packs readable after a restart.

## Phase 2, multiple users and recovery

- One independent logical instance per user.
- The same scope over SQL, vector, ObjectFS and KV.
- Any cross-user read by MemoryID or ContextID returns NotFound.
- Quota, TTL and tombstones work per user.
- A fault after the content write must ABORT; one after content and vector must be able to complete the COMMIT.
- Simulation uses SQLite; real mode only a JDBC metadata database.

## Simulated scope of the package

The hard precondition of a real run is that the JDBC metadata database and RAGSSD are both available. A failed probe of either at any key step must enter `DEPENDENCY_BLOCKED` and write no real PASS; work goes on only after recovery. SEFS is reserved and cannot be used to pass this acceptance.

- 100 target users, each with one memory, prefix KV, prompt, context pack and consumption receipt.
- 20 of each of the five memory types.
- All 72 detailed cases run.
- 0 cross-user leaks over SQL/vector/ObjectFS/KV/context/receipt.
- No collisions among 500 target object IDs.
- All 100 simulated SSD→DRAM→HBM→GPU closures pass.
- MemoryID/content ObjectID/VectorID unchanged after crash recovery.
- 100 users online, 20 concurrent, 2 agents per active user: 40 concurrent chains.
- The logical `Qwen3-70B` scenario with 10 contexts each of 128K, 256K, 512K and 1M.
- All agents deliberately reuse `context_id=live-context`; judged by the full scope and pack ObjectID there are 0 escapes between sibling agents and between users.
- 24 concurrency-boundary cases besides the 72, 96 simulated cases in all.

Run the concurrency replay:

```bash
python3 tools/run_concurrency_boundary_simulation.py
```

It passes when 40/40 chains have a simulated receipt; 1M is accepted and 1M+1 refused; a repeated ContextID in one scope cannot overwrite; ObjectIDs do not collide; memory/vector/KV/pack/receipt IDs survive a restart; and the real results stay NOT_RUN.

None of this is an acceptance of a real metadata database, NVMe performance or a GPU. One logical token is one UTF-8 byte; no Qwen3-70B weights, tokenizer or real KV tensors are loaded. A real site must also measure database restarts, replica failover, RPO/RTO, 10,000 concurrent users, 100,000 instances, SSD endurance and P95/P99 of real context packs.

## Real performance and evidence

Real acceptance records metadata query, vector scan, context pack build, SSD read, DRAM ready, HBM commit, GPU consume, deadline misses, P95/P99, real output tokens, wall-clock and vLLM counters. Missing a target along the way does not stop the later stages, but the final E2E must state the deviations of throughput, TTFT, overlap and stall. Simulated receipts may not enter the real results.

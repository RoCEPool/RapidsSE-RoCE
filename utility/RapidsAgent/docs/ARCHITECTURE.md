# Phase 1+2 architecture and data consistency

The production control plane and data plane form one contract that cannot be split: the JDBC metadata database holds identity, permission, state, transactions and audit; RAGSSD holds memory, vector, prompt, prefix KV and context pack objects. The system proves again at startup and at every publishing step that both are READY, and fails closed when either is lost. SEFS will connect through the same ObjectStore provider interface; until it is certified on its own it stays reserved.

## 1. Control plane and data plane

The metadata database stores the four-level identity, instance state, quota, lifecycle, RAGSSD paths, ObjectIDs, context packs, prefix KV, deadline jobs, consumption receipts and the outbox. Content, vectors, KV and packs are never stored in its rows. RAGSSD holds content objects, 1536-dimension vector objects, prompts, prefix KV and materialised context packs.

Every query must contain `tenant_id/user_id/agent_id/memory_space_id`. Even though `memory_id` and `context_id` are globally unique, neither is an authorisation condition by itself. RAGSSD paths use truncated SHA-256 values of the four-level identity, so no user name appears in a file path.

## 2. Write state machine

```text
PREPARING(SQL)
  → CONTENT_WRITTEN(RAGSSD)
  → VECTOR_WRITTEN(RAGSSD)
  → COMMITTED(SQL transaction + quota)
```

Every state change produces an outbox event. If the process crashes after both objects were written, `recover_preparing` reads and verifies both paths and completes the COMMIT; with only one object it marks ABORTED and cleans up. Only COMMITTED data can become a search candidate.

## 3. Context pack

Python lists the COMMITTED memories of the current IdentityScope, reads their vector objects from RAGSSD, computes the cosine similarity and multiplies it by `importance_score`. Candidates are ordered by P0 to P3, then by score and freshness. At most Top-k=32 are taken, within the token budget and the deadline.

A context pack contains the identity, ContextID, RequestID, deadline, TargetGPU, selected memories, content ObjectIDs, vector ObjectIDs, prompt ObjectID, KVID/KV ObjectID, token count, bytes, drop reasons and state. It also carries the evidence chain `ObjectID→DecisionID→ActionID→MetricWindowID→ProfileVersion`.

## 4. Deadline and consumption closure

```text
READY → FILLING → IN_FLIGHT → CONSUMED → REUSABLE
                   └─ retry budget exhausted → ISOLATED_RETRY_EXHAUSTED

RAGSSD SSD_READ → DRAM_READY → HBM_COMMIT → GPU_CONSUME(vLLM counter)
```

The deadline affects the order and `deadline_met`; it does not end the whole flow. A real provider must prove each stage with raw evidence; the simulated provider only verifies the state machine.

## 5. Isolation and deletion

- Logical isolation: every SQL statement carries the four-level scope.
- Object isolation: paths derive from the hash of the scope, and the pack content verifies the scope again.
- Lifecycle: a TTL scan triggers the tombstone and the deletion of RAGSSD objects.
- Quota: COMMIT updates the instance's `used_bytes` in the same SQL transaction.
- Secrets: credentials reach the JDBC process only through environment variables, never the config or command line.
- Injection: SQL and Java use only PreparedStatement and parameter binding.

## 6. Not part of Phase 1+2

This version does not use Rapids VectorDB, does not implement HNSW and does not treat a simulated HBM commit as a real GPU result. It provides the real provider protocol and fail-closed checks; as the delivery environment has no GPU, it claims no improvement of TTFT or tokens/s.

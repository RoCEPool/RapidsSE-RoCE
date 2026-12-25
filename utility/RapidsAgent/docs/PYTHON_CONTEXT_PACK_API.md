# Python context pack interface

## IdentityScope

```python
scope = IdentityScope(tenant_id, user_id, agent_id, memory_space_id)
```

The four fields together decide search and authorisation. The API has no shortcut that reads across scopes by `memory_id` alone.

## create_instance

Creates a logical memory instance and sets its retention time. A repeated call returns the existing instance and clears nothing.

## put_memory

Writes content, a 1536-dimension vector, type, P0 to P3, token count, importance, session, context, TTL and permission. Content and vector go to RAGSSD; the metadata database records paths and ObjectIDs.

## build_context_pack

Takes the scope, a 1536-dimension query vector, RequestID, a deadline in nanoseconds, the token budget, ContextID, prompt, ModelID, an optional PrefixKVID and TargetGPU. Returns the materialised pack and its ObjectID. States:

- `READY`: completed within deadline and token budget.
- `DEADLINE_DEGRADED`: some objects other than P0 were left out because of the deadline.
- `DEGRADED_REQUIRED_MEMORY_MISSED`: a P0 object did not enter the pack because of the deadline or token budget.

## put_prefix_kv/get_prefix_kv

Prefix KV derives a stable KVID from `Scope + ContextID + ModelID + PrefixHash`. The binary object goes to RAGSSD; SQL stores KVID, KV ObjectID, checksum and TTL. A read verifies scope, ObjectID and checksum.

## enqueue_delivery/process_delivery_queue

A context pack in the deadline queue is claimed by `deadline_ns → priority (P0 first) → queue_sequence`. The provider reports the times of SSD read, DRAM ready, HBM commit and GPU consumption; a real one must also supply raw evidence and the actual vLLM counter. A failed job is retried or isolated, and `process_delivery_queue` goes on with the next.

## verify_consumption_closure

Reads pack and receipt by scope, ContextID and JobID and checks MemoryID, content/vector ObjectID, prompt ObjectID, KVID/KV ObjectID, RequestID, the four stage times and the vLLM counter. Simulation returns `SIMULATION_ONLY`; real mode returns `REAL_EVIDENCE_VALIDATED` only when provider attestation and raw evidence all pass.

## recover_preparing

Scans the PREPARING rows of the metadata database. With both content and vector objects present it completes the COMMIT and records that MemoryID/content ObjectID/VectorID agree; with either missing it ABORTs and cleans up. It also returns FILLING/IN_FLIGHT delivery jobs with budget left to READY.

## purge_expired/delete_memory

First writes the tombstone and outbox event to the metadata database, then deletes the content and vector objects in RAGSSD. A context pack is evidence of a past request and is not altered by an ordinary memory deletion; production data governance can set its own retention for packs.

# RMDP secure E2E protocol

RMDP (Rapids Memory Delivery Protocol) proves that the data of one user's context really went from the metadata database control plane and the RAGSSD object plane, in order, through SSD, DRAM and HBM, was consumed by the given GPU/vLLM, and was finally closed by a database receipt. The protocol version is `rapids.rmdp/1.0`.

## Security goals and boundary

RMDP addresses identity substitution, object tampering, stages out of order, job replay, cross-user/cross-agent use, replacement of the target GPU, simulated evidence posing as real, and a second delivery when the GPU consumed but the database was not yet updated. It does not encrypt memory content; across hosts, TLS/mTLS, least-privilege file systems, trusted boot and a secret manager are still required. Throughput, TTFT, overlap and stall belong to the final performance acceptance and are no PASS condition of the protocol.

Real mode needs two independent keys of at least 32 bytes:

```bash
export RMDP_HMAC_KEY='protocol ledger key from the secret manager'
export RMDP_PROVIDER_HMAC_KEY='endpoint key injected separately into the fabric and the GPU provider'
```

Keys must not be written to configs, reports, logs, context packs, MANIFEST or archives. Simulation creates a random test key with mode `0600` in the simulation evidence directory; it serves replay after a restart and cannot produce a real PASS.

## Closure ticket

Each context gets one single-use closure ticket. It binds the four-level IdentityScope, ContextID, RequestID, manifest root, deadline, security expiry, execution.mode, the target GPU or UNBOUND, a random nonce, the key ID and the policy version, signed with HMAC-SHA256. A target GPU not given when the context was built can be bound once, when the first delivery job is created.

The manifest root covers the prompt digest, MemoryIDs, content ObjectIDs, vector ObjectIDs, prefix KV ObjectID, model, deadline and profile. Once the context pack is on disk, its SHA-256 and ObjectID go into the `OBJECTS_SEALED` receipt and are verified again before every read or delivery.

## Eight-stage state machine

```text
ISSUED
  → DB_COMMITTED
  → OBJECTS_SEALED
  → CONTEXT_READY
  → SSD_READ
  → DRAM_READY
  → HBM_COMMITTED
  → GPU_CONSUMED
  → E2E_CLOSED
```

Each stage receipt holds the ClosureID, a strictly increasing sequence, stage name, event time, hash of the previous receipt, run mode, deadline_met, the stage's evidence and an HMAC signature. `previous_receipt_hash` links all receipts into a chain that cannot be replaced silently. The four stages from SSD to GPU are committed in one atomic ledger update: if any field is invalid, none is written.

The deadline is performance and scheduling information: when missed, `deadline_met=false` is written and the closure goes on. The ticket expiry is a security boundary: an unfinished ticket cannot be delivered after it. A closed chain can still be verified offline and keeps its audit value beyond the TTL.

## Endpoint authentication of the GPU provider

Besides scope, job, context, pack and checksum the delivery request contains `rmdp_closure_id`, `rmdp_ticket_hash` and a one-time `rmdp_challenge`. A real provider must return the same three and compute over a fixed set of fields:

```text
provider_attestation_signature = HMAC-SHA256(
  RMDP_PROVIDER_HMAC_KEY,
  canonical_json(PROVIDER_SIGNED_FIELDS)
)
```

The signed fields include the run mode, the provider's declaration, the three RMDP bindings, scope, job/context/request, pack ObjectID, GPU UUID, bytes, checksum, DRAM/HBM IDs, the four stage times, the vLLM start and end counters and the raw evidence path. Both the fabric and the raw evidence file are checked against the signature. Simulation returns only `SIMULATION_ONLY_NOT_CRYPTOGRAPHIC` and cannot pass real-mode verification.

## Crash recovery and final closure

Simulated and real key IDs stay the same across processes. If the four GPU stages were committed atomically but the process ended before the database consumption receipt was written, a restart restores the original result from the signed ledger and does not call the GPU provider again. The eighth stage `E2E_CLOSED` is written only after the database receipt passed its field checks; `GPU_CONSUMED` by itself is not the final closure.

## Acceptance

```bash
python3 tools/run_rmdp_protocol_acceptance.py
python3 tools/validate_mvp.py
```

The 18 tests cover the normal 8-stage closure, a degraded closure with no memory selected, tampering with ticket, receipt or previous hash, cross-user use, context replacement, repeated jobs, GPU replacement, wrong order, expiry, wrong checksum, a vLLM counter that does not advance, simulation posing as real, a tampered provider signature, verification after a restart, recovery in the narrow window from `OBJECTS_SEALED` to `CONTEXT_READY`, and a GPU that consumed while the database was not closed. The result is `results/simulation/rmdp_protocol_acceptance.json`; while no real database, SSD, HBM and GPU have run, the real results must stay `NOT_RUN`.

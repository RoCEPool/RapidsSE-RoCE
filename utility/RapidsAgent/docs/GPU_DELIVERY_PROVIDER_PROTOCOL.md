# GPU delivery provider protocol

Since V0.7 a real provider must also implement RMDP endpoint authentication. The request adds `rmdp_closure_id`, `rmdp_ticket_hash` and a one-time `rmdp_challenge`; response and raw evidence must return them unchanged, compute HMAC-SHA256 with the environment variable `RMDP_PROVIDER_HMAC_KEY` over the canonical JSON of `agent_memory.delivery.PROVIDER_SIGNED_FIELDS`, and put it in `provider_attestation_signature`. Anything missing, a wrong signature or a replaced challenge blocks the real closure. Full definition: `RMDP_SECURE_E2E_PROTOCOL.md`.

## Purpose

A real provider reads the context pack and prefix KV that RAGSSD located from the SSD, commits them through DRAM staging to the HBM of the given GPU, and has the actual inference consumer consume them. The core does not accept "started", "prefetched" or a simulated count as a real PASS; only a closed GPU consumption receipt proves the data chain.

## How it is started

`delivery.external_command` is an array of strings. `{request}` in it is replaced by the absolute path of the request JSON the core wrote; without the placeholder the path is appended as the last argument. The provider writes one response JSON to stdout and logs to stderr.

The request contains:

- `execution_mode=real`
- the four-level `scope`
- `job_id/context_id/request_id`
- `target_gpu/deadline_ns`
- `pack_object_id/kv_id/kv_object_id`
- `bytes/checksum` of the payload the core delivers

## Hard constraints on the response

The response must contain, equal to the request item by item:

- `execution_mode=real`
- `status=GPU_CONSUMED`
- the full `scope/job_id/context_id/request_id`
- `pack_object_id/kv_id/kv_object_id`
- `gpu_uuid/bytes/checksum`
- `provider_attestation=REAL_SSD_DRAM_HBM_GPU`

It must also contain:

- `dram_buffer_id`
- `hbm_allocation_id`
- `ssd_read_at_ns`
- `dram_ready_at_ns`
- `hbm_commit_at_ns`
- `consumed_at_ns`
- `vllm_counter_start/vllm_counter_end`
- `raw_evidence_path`

The times must satisfy:

```text
ssd_read_at_ns <= dram_ready_at_ns <= hbm_commit_at_ns <= consumed_at_ns
```

`vllm_counter_end` must be strictly greater than `vllm_counter_start`. `raw_evidence_path` must be a readable JSON on the site host that again contains these identity, object, byte, checksum, hardware ID, time and counter fields. The core reads the raw evidence a second time and compares every item; anything missing or different fails closed.

## Deadline and fault tolerance

The deadline is for ordering and for recording punctuality; it is not a performance threshold that ends the runtime. A failed job is retried up to `max_retries`, then marked `ISOLATED_RETRY_EXHAUSTED`, and the next job goes on. After crash recovery, `FILLING/IN_FLIGHT` jobs with budget left return to `READY`.

## Simulation boundary

The simulation provider produces `SIM-DRAM-*`, `SIM-HBM-*` and growing simulated counters to verify the state machine, isolation and completeness of fields. Its attestation is always `SIMULATED_SSD_DRAM_HBM_GPU` and its evidence goes to `evidence/simulation`; it must not be copied to real results or renamed to real evidence.

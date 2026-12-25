# Acceptance cases

## Structure

`tests/acceptance_catalog.py` defines 12 categories of 6 cases each: SQL isolation, vector isolation, ObjectFS isolation, KV isolation, crash recovery, memory API, five memory types, ObjectID mapping, context pack, deadline queue, consumption closure and 100-user isolation. `tools/run_concurrency_boundary_simulation.py` adds 2 concurrency-boundary cases per category, 96 in all. (The Excel workbook that presents the same cases side by side as simulated and real pages exists in Chinese only and is not in this repository.)

Simulated results come from the tools below and can only be `PASS/FAIL` with `SIMULATION_ONLY`. Real results are delivered as `NOT_RUN`, and no simulation can write them. They may be filled in only with `execution.mode=real` and a connected JDBC metadata database, real SSD array and GPU consumer provider, with actual values and paths to raw evidence.

## Simulated replay

```bash
python3 -m unittest discover -s tests -v
python3 tools/run_simulation.py
python3 tools/run_concurrency_boundary_simulation.py
python3 tools/validate_mvp.py
```

A good run has all of:

- all unit and integration tests pass;
- 100 target users each complete memory, vector, ObjectFS, KV, context and consumption receipt;
- 72 simulated acceptance cases PASS;
- 24 concurrency-boundary cases PASS;
- the concurrency scenario is 100 users online, 20 concurrent, 2 agents per active user, 40 chains, contexts of 128K to 1M, logical model Qwen3-70B;
- `closed_loops=100` for the basic replay and `closed_loops=40` for the concurrency replay;
- `cross_user_leaks=0` in both reports and `object_id_collisions=0` in the concurrency report;
- `results/actual/actual_acceptance_NOT_RUN.json` is still `NOT_RUN`.

If a simulated case fails, look up its case ID in `case_results` of `results/simulation/simulation_report.json` for `actual` and `check`, then inspect `runtime/evidence/simulation`. Never change a FAIL to PASS by hand.

## Real acceptance

1. Copy the site config from `configs/agent-memory.real.jdbc.template.json`.
2. Fill in the JDBC URL, driver JAR/class, mounted SSD directories and the real `delivery.external_command`.
3. Confirm `execution.mode=real`, `metadata.provider=jdbc`, `delivery.provider=external_gpu_evidence`.
4. Record at least the actual value, the result and the raw evidence path of each case. The 100-user test needs 100 different `user_id`s, not copies of one simulated result.
5. Consumption-closure cases must be traceable to metadata database rows, RAGSSD ObjectIDs, DRAM buffers, HBM allocations, GPU UUIDs, real wall-clock and vLLM counters.

## Judging

- Isolation, consistent IDs and complete evidence are hard functional requirements; a failure is a FAIL.
- Deadline, TTFT, throughput, overlap and stall are E2E indicators: record a deviation and go on; it does not end the test run.
- A simulated PASS shows only that the program logic and the case chain can run; a real PASS needs evidence from real providers.

# RapidsAgent 0.9.4

The model gateway records every call an agent makes to a model; see MODELS.md.

- `llm.sh`: an agent points its base URL at the gateway, its code does not change. Works with self-hosted
  open models (Qwen, DeepSeek... behind an OpenAI-compatible server) and with the Qwen and DeepSeek clouds.
  Records model, tokens in and out, cached and reasoning tokens, time to first byte, total time and status,
  with the agent's identity and run marker, in RapidsSE. Prompts and replies are not recorded.
- Token counts of streamed calls are obtained without the agent asking, and its stream does not change.
  A recording failure does not touch the model call.
- New dashboard page /llm: tokens in total and per minute, cached share, time and output speed, by model
  and by agent. New tool `model_usage` for the MCP server and ask.sh.
- Model calls stay out of the run views.
- New: tests/test_llm_gateway.py, tools/run_real_se_llm.py, and tools/qwen_local, a repeatable test with a
  real local Qwen3-0.6B; it passed on a ThinkPad (60 of 60 calls recorded, no mismatch).
- This repository holds the English edition: dashboards, tools and guides are translated. The V0.7/V0.8 Word
  manuals and Excel reports are not included.

Not run on Kubernetes, nor against the Qwen or DeepSeek cloud APIs.

# RapidsAgent 0.9.3

- MCP server `mcp.sh` (stdio) with read-only tools for the overview, agent states, failed runs, one agent's
  events and delivery latency. Speaks MCP 2026-07-28 (no handshake) and 2025-11-25 or earlier (initialize).
- Model bridge `ask.sh`: the same tools through OpenAI-compatible function calling, with Qwen (DashScope)
  and DeepSeek built in and `local` for self-hosted models.
- The scope is fixed at start to one user or, for an administrator, all; tool arguments cannot widen it.
- Bundled driver now rapidsse-jdbc 2.0.1: checks every value against what RapidsSE can store (4000 bytes per
  text, 16 digits per DECIMAL, years 1900 to 2155...) before a write and the row count after each LOAD; the
  text null is no longer stored as NULL.

# RapidsAgent 0.9.2

Removed what was left of an earlier project's second database driver; RapidsSE-RoCE is the only database
path. No new function.

- The observer and the dashboard accept only `jdbc:se://`; `k8s-observe.sh` no longer needs `JDBC_PROTOCOL`.
- Credentials are now `RAPIDS_JDBC_USER` and `RAPIDS_JDBC_PASSWORD`; the metadata provider is `jdbc`; the
  installer's option is `--jdbc-url`.
- The Java bridge is `com.rapidsagent.jdbc.JdbcBridge`; the Kubernetes label prefix is
  `ramf.rapidsagent.local/`. Workspaces deployed with the old labels need new ones.
- Fixed a fault of 0.9.1: the identifier check broke the simulation step of `tools/validate_mvp.py`.

The memory service's real mode (the SQL control plane) has not run on a real database. Its SQL uses UPDATE
and DELETE, which RapidsSE does not have, so it works in simulation only; observation events are not
affected.

# RapidsAgent 0.9.1

Corrections after tests on a real RapidsSE-RoCE node (main 2496580, RapidsSE 1.2.0-dev2). The native path of
0.9.0 had only met its own simulated server and could neither connect to a real node nor write events.

- New JDBC driver, source in sejdbc. The former one did not read the server's welcome string.
- RapidsSE has no INSERT: writes become LOADs through the shared directory RAPIDS_SE_SPOOL_DIR, which
  observe.sh check verifies.
- Lifecycle events are written in batches; tasks no longer wait for the database. One run of 250 agents went
  from 22.3 s to 0.2 s.
- Ids with a single quote or a backslash are refused: the first ends the RapidsSE node process, the second
  is lost by the engine.
- The dashboard fetches the whole window in one query by default (RAMF_FLEET_PAGE_ROWS).
- A JDBC bridge that fails to start reports the real reason instead of BrokenPipeError.
- New: tests/test_se_batch.py and tools/run_real_se_fleet.py.

# Phase 1+2 MVP V0.7.1

- `install.sh` became the automatic-scan entry; the parameter-by-parameter one is `install-advanced.sh`. It
  reads the site profile, a 0600 secrets file, the environment and an existing config, scans mounted SSDs,
  Java, the bundled driver and the GPU evidence provider, and asks at most three questions.
- Missing real dependencies give a redacted `BLOCKED` report; no silent switch to simulation. `--dry-run`
  creates nothing.
- Two different 256-bit RMDP keys are generated and kept with the other run variables in a 0600
  `runtime.env`; config, state and reports hold no secret values. The `amctl` wrapper loads them through a
  fixed allow-list, without `source` or `eval`.
- Fixed a narrow crash window after `OBJECTS_SEALED` where metadata was committed but the `CONTEXT_READY`
  receipt was not yet on disk, and a case where the physical tail of a pack was not rolled back when both
  COMMIT and ROLLBACK failed.

# V0.7

- The RMDP secure E2E protocol: signed closure ticket, manifest root, pack seal and an 8-stage hash chain per
  context; one-time binding of ClosureID, JobID and target GPU against replay, reordering and replacement.
- A real GPU provider must return its own HMAC receipt bound to TicketHash and challenge; simulation cannot
  pose as real. The four SSD→DRAM→HBM→GPU stages are written atomically and recovered without a second
  delivery.

# V0.3 to V0.6

- RAGSSD ObjectFS source, FUSE, CLI and a separate real-mode installer included, with a real file-I/O
  acceptance that does not use simulation.
- Mandatory double-provider contract: real mode runs only with `jdbc + ragssd`; a lost provider enters
  `DEPENDENCY_BLOCKED` and its return records `DEPENDENCY_RECOVERED`. SEFS is reserved.
- SQL, vector, ObjectFS and prefix KV unified on the four-level IdentityScope; prefix KV API; context packs
  that carry vector results, prompt, history, prefix KV and the request.
- Deadline queue with P0 to P3, backpressure, retry budget and isolation of failed jobs; SSD→DRAM→HBM→GPU
  consumption receipts.
- 72 acceptance cases plus 24 concurrency-boundary cases (100 users online, 20 concurrent, 2 agents each,
  128K to 1M contexts), all simulated; real results stay NOT_RUN.
- Fixes: sibling-agent isolation, overwriting a context in its own scope, concurrent KV idempotence and
  quota reservation, a race between queue capacity check and enqueue, concurrent `mkdir -p` in RAGSSD, and
  pack rollback that did not restore the physical file.

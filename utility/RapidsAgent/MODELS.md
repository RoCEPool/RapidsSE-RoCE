# Model interfaces

Two directions:

1. **Recording the calls agents make to models** (the model gateway, `llm.sh`): tokens, latency and
   status of every call go into RapidsSE and show on the dashboard's model-call page.
2. **Letting a model query the observation data** (the MCP server `mcp.sh`, the model bridge `ask.sh`).

## The model gateway

The gateway sits between an agent and its model. The agent's code and SDK stay as they are; only the
base URL points at the gateway:

| Where the model is | Base URL the agent uses | Forwarded to |
|---|---|---|
| Self-hosted open weights (Qwen, DeepSeek... behind llama.cpp, Ollama, vLLM or SGLang) | `http://127.0.0.1:8793/local/v1` | `RAMF_LLM_BASE_URL` |
| Qwen cloud | `http://127.0.0.1:8793/qwen/v1` | DashScope compatible mode |
| DeepSeek cloud | `http://127.0.0.1:8793/deepseek/v1` | api.deepseek.com |

With a local Qwen behind Ollama (for vLLM use `http://127.0.0.1:8000/v1`):

```bash
export RAPIDS_JDBC_URL=jdbc:se://rapidsse:9123 RAPIDS_JDBC_USER=... RAPIDS_JDBC_PASSWORD=...
export RAPIDS_SE_SPOOL_DIR=/mnt/spool
export RAMF_TENANT_ID=lab RAMF_USER_ID=U07 RAMF_AGENT_ID=Plan RAMF_MEMORY_ID=dev
export RAMF_LLM_BASE_URL=http://127.0.0.1:11434/v1      # the local model server
bash llm.sh jdbc                                        # the gateway listens on 127.0.0.1:8793
```

In the agent, with any OpenAI-compatible SDK:

```python
client = OpenAI(base_url="http://127.0.0.1:8793/local/v1", api_key="unused")
client.chat.completions.create(model="<local model name>", messages=[...], extra_headers={"x-ramf-run-id": run_id})
```

Dashboard: `bash fleet.sh jdbc --admin`, then http://127.0.0.1:8792/llm . The MCP tool `model_usage` and
`ask.sh` read the same data.

### What is recorded

One `LLM_CALL` event per call in `am_outbox_event`, with tenant, user, agent, run id, pod and namespace:

| Field | Meaning |
|---|---|
| provider, model | source and model name, as the model reports it |
| prompt_tokens, completion_tokens, total_tokens | tokens in, out and in total |
| cached_tokens, reasoning_tokens | input tokens served from cache, reasoning tokens (when the model reports them) |
| first_byte_ms, latency_ms | time to the first byte, total time |
| stream, status, ok, error, finish_reason, tool_calls | streamed or not, HTTP status, success, kind of failure, finish reason, number of tool calls |
| request_bytes, response_bytes | bytes of request and reply |

From these the dashboard and `model_usage` derive tokens per minute, the cached share, median and P95
time, output speed (tokens out / generation time, from the first byte for streamed calls), failures, a
split by model and by agent, and the slowest calls.

- **Prompts and replies are never recorded**, and never logged.
- A model reports token counts for a streamed reply only when the request has
  `stream_options.include_usage`. If the agent did not ask, the gateway asks in its place and removes the
  extra chunk again: the agent sees the stream it would get directly.
- Recording happens after the reply went to the agent, in batches. A database problem does not touch the
  model call; it is logged once, and `/healthz` shows how many calls were not recorded.
- These events stay out of the run views and their figures.

### Identity and deployment

The gateway's identity comes from its own environment; a request cannot pose as another user.

- One gateway per agent pod (sidecar): set `RAMF_AGENT_ID`; the pod's identity comes from `POD_NAME`,
  `POD_NAMESPACE` and `POD_UID`.
- One gateway for several agents of one user: leave `RAMF_AGENT_ID` out; each request names its agent in
  the `x-ramf-agent` header, and only agents of that user in the roster are accepted.

The agent may give a run id in `x-ramf-run-id`. For cloud models the agent can send its own key, or the
key can be set on the gateway alone (`DASHSCOPE_API_KEY`, `DEEPSEEK_API_KEY`), which adds it when the agent
sends none; a gateway holding a key listens on localhost only unless told otherwise. Without a database,
`bash llm.sh sqlite` records to a local file.

### Tests

- `tests/test_llm_gateway.py`: against a stand-in model server on localhost.
- `tools/run_real_se_llm.py`: on a real RapidsSE-RoCE node, 5 agents make 200 concurrent calls (half
  streamed); all are recorded and the token totals read back from RapidsSE are exact. The gateway adds
  about 0.4 ms per call. Result: results/llm/real-se.json.
- `tools/qwen_local/run_qwen_local.py`: **with a real model.** It downloads llama.cpp and the official
  Qwen3-0.6B (both SHA256-checked), starts the model and the gateway, lets 5 agents make 60 calls and
  compares each recorded call with what the model returned to the agent.

  ```bash
  python3 tools/qwen_local/run_qwen_local.py --work /tmp/qwen                          # run the test
  python3 tools/qwen_local/run_qwen_local.py --load /tmp/qwen/calls.db --reset-table   # copy into RapidsSE
  ```

  With RAPIDS_JDBC_URL set, the first command writes straight to RapidsSE. Run on a ThinkPad (Linux VM, 4
  CPU cores, no GPU): 60 of 60 calls recorded, no mismatch - 29 plain, 29 streamed (14 of them without
  asking for token counts) and 2 malformed on purpose, recorded as failed. There the calls were first
  recorded to a file and then loaded into RapidsSE, where all 60 read back identical. Results:
  results/llm/qwen-local.json and results/llm/qwen-local-rapidsse.json. The speeds in them are those of a
  small CPU machine.

Not tested: writing to RapidsSE live from a real model's calls; the Qwen and DeepSeek cloud APIs; Ollama,
vLLM and SGLang (the real model ran behind llama.cpp); a real SDK such as `openai` through the gateway.
The model-call page was checked through its data interface and a syntax check only, not in a browser. For
a provider's API: `python3 tools/run_real_se_llm.py --reset-table --live qwen` (or `deepseek`), which
compares the recorded token counts with the provider's own.

---

# Letting a model query the observation data

A model calls tools to see how the agents are doing, then answers in plain language. Both entrances share
one set of read-only tools (agent_memory/insight.py).

| Way in | Command | For |
|---|---|---|
| MCP server (stdio) | `bash mcp.sh` | any MCP client, which starts it as a subprocess |
| Model bridge | `bash ask.sh` | Qwen, DeepSeek and any OpenAI-compatible function-calling endpoint, self-hosted ones included |

## Tools

| Tool | Answers |
|---|---|
| `fleet_overview` | totals of the last 5 minutes: users, agents, runs running/succeeded/failed, event rate, missed deadlines |
| `list_agents` | the state of each agent's latest run (running, succeeded, failed, idle), run id, pod, namespace; can be filtered by state |
| `failed_runs` | runs that failed in the last 5 minutes, with user, agent, run id, pod and namespace |
| `agent_events` | the latest events of one agent (not limited to 5 minutes) |
| `delivery_latency` | median, P95 and maximum of each memory-delivery stage (SSD→DRAM→HBM→GPU), missed deadlines, the slowest deliveries |
| `model_usage` | the calls the gateway recorded: number, failures, tokens, cached and reasoning tokens, time, first byte and output speed, by model and by agent, over a chosen window |

All are read-only. The scope is fixed when the process starts: every user of the roster with `--admin`,
otherwise only `RAMF_USER_ID`. No tool argument can widen it; a model that asks for another user gets a
refusal. Agents outside the roster are only counted.

## MCP server

```bash
bash mcp.sh demo --admin            # demo data (50 x 5), no database
RAMF_USER_ID=U17 bash mcp.sh jdbc   # real data, one user
bash mcp.sh jdbc --admin            # real data, whole tenant
```

`jdbc` mode takes the same environment as fleet.sh: RAPIDS_JDBC_URL, RAPIDS_JDBC_USER,
RAPIDS_JDBC_PASSWORD, RAMF_TENANT_ID and optionally RAMF_ROSTER. A client configuration (the file's place
differs by client, its structure hardly does):

```json
{
  "mcpServers": {
    "rapidsagent": {
      "command": "bash",
      "args": ["/opt/RapidsAgent/mcp.sh", "jdbc", "--admin"],
      "env": {
        "RAPIDS_JDBC_URL": "jdbc:se://rapidsse:9123",
        "RAPIDS_JDBC_USER": "...", "RAPIDS_JDBC_PASSWORD": "...",
        "RAMF_TENANT_ID": "lab"
      }
    }
  }
}
```

One process speaks both eras of the protocol: 2026-07-28 (no handshake, the version in each request's
`_meta`, `server/discover`) and 2025-11-25 or earlier (`initialize`; 2025-06-18, 2025-03-26 and 2024-11-05
too). Standard output carries protocol messages only; logs go to standard error. Only the stdio transport
is implemented: the server runs beside its client and listens on no port.

## Model bridge

```bash
export DASHSCOPE_API_KEY=...        # Qwen
bash ask.sh --provider qwen --admin jdbc "Which agents failed in the last 5 minutes, and on which pods?"

export DEEPSEEK_API_KEY=...         # DeepSeek
bash ask.sh --provider deepseek --admin jdbc "Which deliveries were slowest, and at which stage?"

# self-hosted open weights
bash ask.sh --provider local --base-url http://localhost:8000/v1 --model Qwen3-32B --admin jdbc "..."
```

| Provider | Default base URL | Default model | Key variable |
|---|---|---|---|
| `qwen` | https://dashscope.aliyuncs.com/compatible-mode/v1 | qwen-plus | DASHSCOPE_API_KEY |
| `deepseek` | https://api.deepseek.com | deepseek-flash | DEEPSEEK_API_KEY |
| `local` | give `--base-url` | give `--model` | RAMF_LLM_API_KEY (optional) |

`--base-url`/`--model` or RAMF_LLM_BASE_URL/RAMF_LLM_MODEL override them. Qwen keys belong to a region, and
Alibaba Cloud also documents per-workspace addresses
(`https://{WorkspaceId}.cn-beijing.maas.aliyuncs.com/compatible-mode/v1`): use the address the key was
issued for. `--json` prints the answer, every tool call and the token usage.

- Keys are read from the environment only and never printed.
- **Tool results go to the model's provider**: user ids, agent names, pod names, namespaces, run ids and
  timings. Use `local` with a self-hosted model when these must not leave the network.
- Non-local addresses must be https; add `--allow-http` for plain http inside a trusted network.
- At most 8 rounds of tool calls; a tool result above 24,000 characters is cut, with a hint to the model.
- 429 and 5xx are retried twice; other errors show the provider's own message.

OpenAI's and Anthropic's clients support MCP, so they can use the MCP server; the bridge has no entries of
its own for them.

Tests: `tests/test_insight_mcp.py`, `tests/test_ask.py` (against a scripted endpoint on localhost) and
`tools/run_real_se_mcp.py` (on a real RapidsSE-RoCE node, results/mcp/real-se.json). **No request has been
sent to the real Qwen or DeepSeek APIs** and no real MCP client product has been connected. With a key:
`python3 tools/run_real_se_mcp.py --reset-table --live qwen` (or `deepseek`) checks that the model really
called the tools and names the failed run just written.

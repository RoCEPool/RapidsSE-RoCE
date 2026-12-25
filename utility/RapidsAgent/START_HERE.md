# Connecting agents to RapidsSE

For the multi-user dashboard read FLEET.md first. This page covers the single-user view, connecting to a
real node, and writing events from an agent.

## Local check

`bash observe.sh demo` with Python 3.10+, then http://127.0.0.1:8791 (`--port 8792` changes the port).
Three threads run 60 rounds each and the page stays up until Ctrl+C. The simulated tasks write memories
through the original AgentMemoryService; the reviewer raises a test error now and then. This mode uses a
temporary SQLite database and simulated disks - no model, GPU, Kubernetes or real database. Run it in a
terminal without the RAMF identity variables. `RapidsAgent_Replay.html` is an offline replay.

## A real node over JDBC

The observer reads the existing table am_outbox_event. It needs JDK 17 or 21 (tested with 21). Let the
runtime environment supply RAPIDS_JDBC_USER, RAPIDS_JDBC_PASSWORD, RAMF_TENANT_ID and RAMF_USER_ID, with a
database account that can only read the scope in question; keep the password out of the URL. The browser
always queries the tenant and user chosen by the server and filters by agent_id. The service listens on
localhost only and has no web login: it is meant for a trusted single-user environment.

The driver `vendor/se/rapidsse-jdbc-2.0.1.jar` is bundled; `jdbc:se://host:port` loads
io.rocepool.rapidsse.jdbc.Driver. The default port is 9123, but the target's cluster.config decides. The
native protocol is clear text: use it in a trusted isolated network or through a protected tunnel, and
never expose it to the internet. Put no options in the URL; the variables below set the driver options.

```bash
export RAPIDS_JDBC_URL='jdbc:se://se-host:9123'
bash observe.sh check && bash observe.sh jdbc
```

`check` runs a real event query with the tenant and user bound; zero rows only show that the query works.
Without the driver, the table or a connection it stops and never falls back to demo data. If the
connection breaks later the page shows offline; restart the command once the service is back. The bridge
times out after 20 seconds and disconnects; after an interrupted write, check the database before you
retry.

For a database inside a Kubernetes cluster, on a machine with kubectl and access, set KUBE_CONTEXT,
DB_NAMESPACE, DB_SERVICE and DB_PORT besides the identity variables, run `bash k8s-observe.sh check` and
then `bash k8s-observe.sh`. It forwards only the given service and stops forwarding on exit. This path has
only had a Bash syntax check.

## Marking every run

Memory and delivery events already carry tenant_id, user_id, agent_id and memory_space_id.
`workspace-kit/coder-template/main.tf` keeps RAMF_AGENT_ID and the label ramf.rapidsagent.local/agent and
adds POD_NAME, POD_NAMESPACE and POD_UID through the Downward API. Other pod templates should inject them
too, keeping the case of the original ids. The template has not been applied to a cluster.

### Writing straight to RapidsSE

Use a separate observation database. If it has no event table, run sql/003_se_observer.sql once in an
empty test database; no script drops tables or runs it by itself. Give producers their own write
permission. The writing process needs RAMF_TENANT_ID, RAMF_USER_ID, RAMF_AGENT_ID, RAMF_MEMORY_ID,
RAPIDS_JDBC_URL, RAPIDS_JDBC_USER and RAPIDS_JDBC_PASSWORD. Each process reuses its connection.

```python
from agent_memory.observer import jdbc
from agent_memory.se_events import observed_task

with jdbc() as db:
    with observed_task(db) as run_id:
        result = agent.run(task)
```

RapidsSE has no INSERT statement: a node can only LOAD data from a file. The writing process therefore
also needs RAPIDS_SE_SPOOL_DIR, a directory that both this process and the RapidsSE node can see. The
driver writes each batch to a file there, has the node load it and deletes it. Set
RAPIDS_SE_SPOOL_SERVER_DIR when the node mounts the directory elsewhere. In Kubernetes this is one volume
mounted in the agent pods and the database pod. `bash observe.sh check` proves with an empty file that the
node can read the directory, and reports EC_INVALID_FILE when it cannot.

JDBC sessions write in batches: events are queued and a background thread merges them every 200 ms into
one multi-row INSERT (one LOAD on RapidsSE), so tasks do not wait for the database. RAMF_EVENT_BATCH_MS
changes the interval; 0 restores synchronous single writes. Closing the session or a normal exit writes
the rest; `agent_memory.se_events.flush_events(db)` does it on demand. A batch that fails three times in a
row is dropped and the next call raises EventWriteError with the number lost. Killing the process loses
events not written yet.

Tenant, user, agent and memory-space ids may not contain a single quote or a backslash: in RapidsSE 1.2.0
a quote inside a string literal ends the node process and a backslash is lost, so this package refuses
such ids.

This path records start, success and failure, and does not need RAGSSD. Do not wrap the same call in the
next entrance as well. Writes are auto-committed; a failure or disconnection can leave incomplete events,
so check the run_id before you retry. The reading side runs only SELECT, plus the empty-file LOAD probe in
`check`. The agent's code has to call this entrance; nothing records lifecycle events by itself.

### The original memory service

Keep a backend with multi-statement transactions, and verify that ability before changing the
configuration. RapidsSE's single-statement auto-commit cannot carry the atomic transactions of the full
memory service; this package refuses to switch it to manual transactions.

At the entrance of a task that already has an AgentMemoryService instance (identity is its IdentityScope):

```python
from agent_memory.run_tags import observe_run
with observe_run(service, identity) as run_id:
    result = agent.run(task)
```

Each call generates a unique id; pass run_id when the scheduler has its own. With process or thread pools,
enter the context in the thread that does the work. The writing side needs a real core configuration: see
configs/agent-memory.real.jdbc.template.json, set metadata.jdbc.url, driver_jar and driver_class to the
database the reader uses, and auto_initialize_schema to false if the tables exist. The observer's
environment variables do not change the writer's configuration. Check the dialect, transactions and
indexes of sql/001_agent_memory_schema.sql in an isolated test database first; it has not been tested on
RapidsSE.

To accept an installation, run two different agent_ids in parallel, then one agent_id twice in parallel.
The run_id and pod UID of RUN_STARTED, the memory events and RUN_SUCCEEDED or RUN_FAILED must match the
task's log, and nothing may be visible across tenants. Use the database's own configuration and logs to
confirm that the table lies on the intended RoCE storage: a successful JDBC query does not prove the data
path behind it.

## Model calls, and asking a model

`bash llm.sh jdbc` starts the model gateway; `bash mcp.sh jdbc --admin` the MCP server; `bash ask.sh
--provider qwen|deepseek|local --admin jdbc "question"` asks a model about the data. See MODELS.md.

## Limits

The events use the original outbox; the run marker is in `_ramf_run` of payload_json, and the browser gets
only ids, times and event types. Events without a marker show a dash. A pod label alone cannot tell runs
apart. A killed program may leave no end event, and a recent event does not prove that it is alive. Before
scaling up, assess the effect of the additional events on outbox consumers, the write load, retention and
backlog.

The single-user page asks for the latest 200 events about one second after each query and can miss short
bursts. The database returns whole payloads, filtered locally by an allow-list; a production deployment
should consider a redacted view, a composite index, incremental reads and controlled authentication. This
package has not been deployed to a production cluster and promises no throughput or latency.

## Building and verifying

The driver is rapidsse-jdbc 2.0.1, written from the v5 wire protocol documents and message definitions of
this repository (main at 2496580c017152a686756d72c11356c02640e870). Source and tests are in sejdbc; built
with JDK 21 for Java 11 bytecode.

```bash
(cd sejdbc && ./build.sh && cp build/rapidsse-jdbc-2.0.1.jar ../vendor/se/)
python3 -m unittest discover
```

Acceptance on a real node (recreates am_outbox_event: use a test database):

```bash
export RAPIDS_JDBC_URL='jdbc:se://se-host:9123' RAPIDS_SE_SPOOL_DIR=/shared/dir
python3 tools/run_real_se_fleet.py --reset-table    # 50 x 5 agents, isolation, 30 s of load
python3 tools/run_real_se_llm.py --reset-table      # model gateway
python3 tools/run_real_se_mcp.py --reset-table      # tools, MCP server, model bridge
```

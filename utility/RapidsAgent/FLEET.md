# The 50 x 5 fleet dashboard

`RapidsAgent_250.html` is an offline replay of the admin view: open it in a browser. It starts close to the
moment when the 250 runs overlap. Drag the time slider or pause, then pick a user, click a cell, filter failed
runs or export CSV. The full replay is for administrators only; choosing a user in the browser is a
filter, not authentication.

## Running it

In this directory, with Python 3.10+ (and JDK 17+ for JDBC). Open http://127.0.0.1:8792 on the same
machine; the model-call page is at http://127.0.0.1:8792/llm , see MODELS.md.

- Demo replay, admin: `bash fleet.sh demo --admin`
- Demo replay, one user: `RAMF_USER_ID=U17 bash fleet.sh demo`
- Real data, one user: `bash fleet.sh jdbc`
- Real data, whole tenant: `bash fleet.sh jdbc --admin`

The JDBC variables are those of START_HERE.md: RAPIDS_JDBC_URL, RAPIDS_JDBC_USER,
RAPIDS_JDBC_PASSWORD and RAMF_TENANT_ID; for a personal instance a trusted deployer also sets
RAMF_USER_ID. RAMF_ROSTER names the table of real users and agent ids, in the format of fleet.json. The
default has U01 to U50 with five agents each: Plan, Search, Code, Review, Test. Reports from outside the
roster are counted and flagged. Where the data holds only run markers, the other figures stay empty.

## Isolation and figures

Each instance is fixed to one identity scope on the server side and listens on the local machine only.
Personal queries carry tenant_id and user_id conditions; an administrator sees all data of the given
tenant. A trusted deployer must control who can start it and who holds the database credentials. Give
users in separate workspaces only their personal instance. A shared portal needs its own authentication,
permission mapping and controlled database access. Do not share an admin instance or a full export with
ordinary users.

Figures cover the events of the last 5 minutes and can be narrowed to 1 minute. The window normally comes
back in one query (at most RAMF_FLEET_PAGE_ROWS rows, default 20000); beyond that it is split by time
recursively, up to 96 queries, and then flagged as incomplete. RapidsSE compiles each new SQL text in
about 0.2 s, so fewer queries are faster. The interface caches for 5 seconds. It never falls back to the
demo database. A long run may have its start outside the window. Without a heartbeat nobody can tell
whether a pod is alive; a run without an end after 30 seconds is a hint, not a fault. Runs are paired by
user, agent, memory space and run id, so agents with the same name are counted apart. On-time consumption
covers only receipts that have deadline_met. The SSD, DRAM, HBM and consumption timestamps must be in
order and use one clock. Raw payloads are never sent to the browser.

## Results on a real RapidsSE-RoCE node

One node, 2-core test machine, RapidsSE 1.2.0-dev2; result file results/fleet/real-se.json. 250 agents
running once at the same time: 500 events written in 0.2 s in a single statement, with a median 0.07 ms
added to each task. (The one-by-one writes of 0.9.0 took 22.3 s on the same node.) Admin view 0.39 s,
personal views 0.37 s median; each of the 50 users sees only their own 5 agents.

Running for 30 s with one task per agent every 0.2 s writes about 1,800 events per second, all of them
stored. At that rate the 5-minute window holds more than 70,000 events and one refresh of the admin view
takes about ten seconds: it fetches raw events, and at such volumes should aggregate in the database
instead. Not run on Kubernetes or on a multi-node cluster.

## What the demo data is

250 Python threads through EventWriter and observe_run on a temporary SQLite database, with barriers that
prove the runs overlap: 243 succeed, 7 fail on purpose, 500 lifecycle events. Another 10,398 history
events are synthetic. Names, pods, history, delivery and GPU figures are samples.

`python3 -m unittest discover` runs the regression tests, `python3 test-http.py` checks the personal
interface and that an override parameter is refused, and `node test-ui.cjs` checks the page's script
against a minimal DOM; the page was not inspected in a real browser.

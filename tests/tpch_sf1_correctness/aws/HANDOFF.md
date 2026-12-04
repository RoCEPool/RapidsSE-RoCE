# TPC-H SF100 on AWS, two nodes: RapidsSE against DuckDB, and the branch against main

## What the run is to confirm

1. What the lock changes of the branch `cluster-hardening` (PR #92) are worth on two machines with
   48 cores each, which no local machine can show: the same machines build and time `main` and the
   branch one after the other (load, first statement on each table after the load, 22 queries).
2. Whether a two-node RapidsSE cluster runs TPC-H SF100 at all, and how it compares with DuckDB.

## Pass criteria

- The cluster forms and both builds load the data (the first SF100 run never got past this point).
- Branch: all 22 queries finish (1 h per query at most) and every result matches DuckDB
  (decimals within 0.01, everything else exact).
- The report holds, for main and for the branch: load time, first count(*) of each table, first
  and best time of each query; and for the branch against DuckDB: per-query times, phases, totals.
- Expected from the lock work, to be confirmed or refuted: the first count(*) of lineitem takes
  minutes on main (serial) and seconds on the branch; the load is faster on the branch.

A query that fails or times out on `main` is a result, not a failure of the run.

## Machines and cost

- 2 x r6a.12xlarge (48 vCPU, 384 GiB each), on demand, one cluster placement group, us-east-2 (the region the account uses).
  About 2.72 USD/h each (5.44 USD/h together; the survey prints the current price).
- SF100 needs about 460 GiB in RapidsSE (4.6 GiB per scale factor, measured at SF1 and SF2), half
  on each node. DuckDB runs on node 1 alone.
- Expected 2 to 3 hours (11 to 16 USD). Every instance shuts itself down after `max_hours` (5:
  27 USD at most), and the job terminates them in any case.

## Steps (all automated)

1. Copy `tpch-sf100-aws.yml` into rocepool-fs as `.github/workflows/tpch-sf100-aws.yml`, with the
   secret names rocepool-fs uses for the rocepool-ci credentials.
2. Run it with `mode=survey` (free). Check: identity rocepool-ci; on-demand standard vCPU quota at
   least 96 beyond what is running; price; AMI; a zone that offers the type.
3. Ask for the cost approval with the survey numbers. Then `mode=run` with the defaults
   (`nodes=2`, `ref=cluster-hardening`, `base_ref=main`, `sf=100`).
4. While it runs: the branch `tpch-sf100-status` of rocepool-fs holds `status.md` (every 150 s),
   the partial comparison numbers and, at the end, `matrix.md`. Post `status.md` to the chat every
   20 minutes.
5. At the end: the artifact `tpch-sf100-aws` holds logs and reports; the last step lists any
   instance of the run still alive (there must be none).

## What was rehearsed free

`tpch-scale-dryrun` (RapidsSE-RoCE) runs `run_scale.sh` exactly this way on a GitHub runner:
node 2 reached by ssh at another address (network namespace), from its own directory, with the
comparison against `main`, at SF2: 22/22 PASS.

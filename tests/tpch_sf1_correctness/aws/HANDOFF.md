# TPC-H SF100 on AWS: RapidsSE against DuckDB

What the run confirms, and the pass criteria:

- Goal: on one r6a.24xlarge (96 vCPU, 768 GiB), run the 22 TPC-H queries at SF100 on RapidsSE and
  on DuckDB, and get the per-query times, the totals, the ratio and both load times.
- Pass:
  - all 22 queries finish on RapidsSE without running out of memory or timing out (1 h per query);
  - every result matches DuckDB (decimals within 0.01, everything else exact);
  - the report (`matrix.md`) is produced.
- Cost: on demand about 5.4 USD/h, expected 1.5 to 3 h, cap 4 h (about 22 USD). The instance shuts itself
  down after `max_hours`; the job terminates it in any case.

Steps (all automated):

1. Copy `tpch-sf100-aws.yml` into rocepool-fs as `.github/workflows/tpch-sf100-aws.yml`. Use the secret
   names that rocepool-fs already uses for the rocepool-ci credentials.
2. Run it with `mode=survey` (free). Check:
   - the identity is rocepool-ci;
   - the on-demand standard vCPU quota is at least 96, counting what is already running;
   - the price;
   - the AMI.
3. The ref to build is `aws-sf100-survey`: it is main plus the scale-aware harness and this
   script. Use `main` only once that branch is merged.
4. Ask for the cost approval with the survey numbers, then run it with `mode=run`.
5. While it runs:
   - the branch `tpch-sf100-status` of rocepool-fs holds `status.md`, refreshed every 150 s, and
     `matrix.md` once the run ends;
   - post `status.md` to the chat every 20 minutes.
6. At the end, the artifact `tpch-sf100-aws` holds the logs and the report. Check in the AWS console
   API that no instance tagged `tpch-sf100-*` is still running.

The instance script `run_scale.sh` passed a free dry run of the whole chain at SF0.1 (22/22 PASS) on a clean
Ubuntu 24.04 container (workflow `tpch-scale-dryrun` of RapidsSE-RoCE).

# Joining two streams: what the SF100 run asks for

Status: findings and plan. Nothing here is implemented.

## What was measured

TPC-H SF100 on two nodes of 48 cores (5 December): RapidsSE 104.2 s for the 22
queries, DuckDB 11.6 s on one such node. Q09 (52 s) and Q10 (20 s) are seven
tenths of the RapidsSE time.

Stage handler times on SF1, two nodes, four partitions (`/stageTimes`, all 22
queries, 4221 ms summed over the partitions):

| what the stage does | share |
|---|---|
| joins lineitem or orders | about 51% |
| scans a table (Q01 alone is most of it) | 23% |
| everything else | the rest |

At least 36% is in stages whose rows arrive by a broadcast. The heaviest
stages are all the same shape: Q09 joins orders (325 ms) and lineitem
(283 ms), Q07 joins orders (145 ms), Q21 joins orders (100 ms), Q19 joins
lineitem (114 ms), each after a broadcast. A broadcast sends every row to
every partition: four in this measurement, 48 in the SF100 run.

## Why the rows are broadcast

A join in RapidsSE is a stream meeting a table where the table lies. The
stream has to go to the partitions that hold the matching rows:

- the table is partitioned on the joined column: each row goes to one
  partition (unicast or hash cast);
- it is not: each row goes to every partition (broadcast), and every partition
  stores the arriving rows to hash them. That is the memory of Q09 at SF100
  (325 GB of 369 GB on each node).

`schema.sql` partitions orders on `o_custkey`, lineitem on `l_orderkey`. So
lineitem joined with orders, which nine queries do, never meets in one
partition. Partitioning orders on `o_orderkey` instead (measured, SF1, two
nodes): Q09 255 -> 198 ms, Q21 215 -> 156 ms, Q12 105 -> 69 ms. But Q13 and Q22
then fail with EC_NOT_IMPLEMENTED: an outer join and a NOT EXISTS need the
inner table partitioned on the joined column, because whether a row has a
match is a fact about all partitions together. That is why orders is
partitioned on `o_custkey` today.

## What DuckDB does

One process, shared memory, no partitions: the smaller input is hashed into
one table and the threads probing with the larger input all read it. Either
input can be the result of other operators. Nothing is sent to "every
partition".

## The gap

RapidsSE cannot join two streams. One side of every join is a base table read
in place, through its index, its join hash or a scan of its key column. From
that follow the indexes that had to be built, the join hash of a whole table,
the broadcast, and the rule that outer and anti joins need the inner table
partitioned on the joined column.

The equivalent of DuckDB's hash join in a partitioned engine is the
repartitioned hash join: both inputs are sent to the partition of the hash of
the join key; one is stored there in a hash, the other probes it. Each row
goes to one partition whatever the tables are partitioned on, and inner,
outer, semi and anti joins are all decided in the partition, where every row
of a key is.

## How it fits the linear pipeline

A pipeline is one chain of stages. Q22 already restarts a table access in the
middle of its chain: the average is computed on the origin, its one row is
broadcast and the next stage reads customer again. The same shape carries a
join of two streams:

1. the build input runs first and ends, after a hash cast on the join key, in
   a new operator that stores its rows in a hash of the partition (kept for
   the job, freed with it);
2. at the end of its input that operator sends one row on, and the following
   stages produce the probe input from it;
3. the probe input, after a hash cast on the join key, meets a second new
   operator that looks its rows up in the stored hash: inner, left outer,
   semi or anti.

Two operators (store, probe), their generated code, and the optimiser
transform that uses them.

## What was built (steps 1 and 2)

The redistribution of the inner side of an outer join, EXISTS or NOT EXISTS
whose table is not partitioned on the joined column (one integer key, at most
eight such joins a statement; job tag `/optimiser_off_redist` refuses the
query as before).

- `Card_Deck::eAddStageCast_toPrev_cast`: where the query was refused, the
  arriving rows are hash cast on the join key instead, and the join is noted
  (`STORE::RedistPlan`). The operator carries `REDIST_<letter>`.
- `CombinedSrc.cpp`: the join's generated code reads the cells of a stored row
  in place of a row of the table (`vRedistInflate`); a constraint that reads
  the inner table only is left to the stages that send the rows
  (`vRedistConstraint`).
- `Steps_Optimiser.cpp` (`vRedistStages`): after the code of the join is
  made, five stages per join are written in front of the first stage: scan the
  table, filter, project the columns the join reads and the key `RD_KEY_<x>`,
  hash cast; store (a hash join that only stores, `m_iRedist`); count to the
  origin and broadcast one row. They go through the optimiser as written.
- `OP_scan.sen`: `scan <table> after the rows of <stage>`. The first scan of
  the query waits for that row, so it never reads before every partition has
  stored its rows.
- `IndexTree.cpp`: the stored rows of a partition are kept by job, join and
  partition (`vExtern_RedistDonate`), made into a join hash whose references
  are the stored rows (`vExtern_RedistAttach`), and freed with the job.
- Tests: `Regression/redistJoin.test` (NOT EXISTS, EXISTS, outer join, with
  and without a constraint on the inner table, the shapes of Q13 and Q22);
  `Regression/ptnDirectory.test` now expects the rows of the outer join.

orders is now partitioned on `o_orderkey` in `schema.sql`.

## Measured (SF1, two nodes, 4 partitions each, warm, best of 2 repeats, two runs)

| Query | orders on o_custkey | orders on o_orderkey + redistribution | change |
|---|---|---|---|
| Q04 | 178 | 120 | -33% |
| Q09 | 449 | 346 | -23% |
| Q10 | 419 | 341 | -19% |
| Q12 | 130 | 90 | -31% |
| Q21 | 298 | 256 | -14% |
| Q13 | 163 | 377 | +131% |
| Q22 | 156 | 302 | +94% |
| 22 queries | 4800 | 4905 | +2% |

Same rows in all 22 queries (Q01 differs in the fifth decimal of an average,
the known summation order). Stage time of the first executions: 90.7 s and
90.1 s. Q13 and Q22 now scan and send all of orders each time (stage R01:
0.6 s and 0.3 s of stage time for 1.5 million rows) and build the hash in the
probe stage; the joins that were broadcast into orders are now local.

What changes with scale: a broadcast row is looked up in every partition, so
its cost grows with the partitions (8 here, 96 at SF100); a redistributed row
goes to one. At SF100 Q13 and Q22 took 1.4 s and 0.5 s, Q09 52 s with 96% of
it in two broadcast-fed stages, Q12 1.9 s, Q21 2.4 s, Q04 0.8 s. More than 8
partitions could not be measured here (12 per node runs out of memory at
SF1 in 7 GB).

## Order of work

1. The two operators and their code, with regression tests that use them
   through a job tag on plain joins, checked against the index join.
2. The transform for NOT EXISTS, EXISTS and the outer join when the inner
   table is not partitioned on the joined column (they are refused today).
   Then orders can be partitioned on `o_orderkey`; Q13 and Q22 are the tests.
3. Measure the 22 queries on two nodes with orders partitioned on
   `o_orderkey`; SF2 rehearsal; then SF100.
4. The transform for inner joins that are broadcast today with many arriving
   rows (Q09, Q07, Q19, Q21 into lineitem by part or supplier key).
5. Q10: the aggregation by `o_custkey` runs on the origin and its groups are
   broadcast to customer. With the probe operator the groups can be hash cast
   instead; a first attempt to hash cast them into the index join failed (a
   hash operator in a stage of the origin has no generated code).

Not explained yet, to be looked at after step 3 with stage times from an
SF100 run: Q09 chooses another join order at SF100 than at SF1 (it starts
from all of orders); Q02 (25 times DuckDB) and Q11 (17 times).

## Where things are

- Branch `lazy-cluster` (pull request 100, not merged): join hash without a
  budget, the decimal division fix, the scale-run fixes and this note.
- `tests/tpch_sf1_correctness/scripts/stage_times.py`: the stage times above.
- Partitioning orders on `o_orderkey`: done in `schema.sql` (steps 1 and 2 above).
- The attempt at Q10 (hash cast of a column the stream made, in
  `Card_Deck::eAddStageCast_toPrev_cast`) passed the optimiser and crashed in
  the generated code of the origin stage. It is not in the tree.
- The SF100 run: rocepool-fs, workflow `tpch-sf100-aws.yml` on branch
  `tpch-sf100-lazy`, results on branch `tpch-sf100-status` (`final/`).

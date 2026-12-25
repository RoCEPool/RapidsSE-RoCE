# Idle threads help with the work of a stage

## Problem

The work of a query is cut into partitions, and one thread runs a stage of a
partition. The number of partitions is fixed when the data is loaded (24 a
node on the 48-vCPU machines of the TPC-H SF100 runs), so a stage never uses
more threads than that, and at its end the partitions that are done wait for
the slowest. In the SF100 run of 2026-12-25 (two nodes, 96 vCPUs) about 36
vCPUs were busy on average. Five stages do 40% of all the work:

| stage | handler time, all partitions | what it does |
|---|---|---|
| Q18 S01 | 42.8 s | lineitem scanned and grouped by `l_orderkey` |
| Q13 S02 | 40.8 s | customers joined to orders, counted by customer |
| Q09 S05 | 39.5 s | lineitem scanned against the stored rows of a hash join |
| Q09 S06 | 37.8 s | orders scanned against stored rows, and grouped |
| Q01 S01 | 24.7 s | lineitem scanned and grouped |

DuckDB hands out pieces of a table to whichever thread is free.

## What is done

`StageHelp.cpp` keeps a pool of threads, one per hardware thread
(`SE_STAGE_HELPERS=<n>` in the environment of the node sets another number, 0
or 1: nobody helps). They sleep until a stage has pieces to give away. A
thread comes only while fewer threads run stage code than the machine has, and
leaves after the piece at hand when there are more: helpers take what is idle
and do not compete with the partitions. Of several stages it takes the one
with the most pieces left for each thread already on it.

A helper runs the same generated row handler as the partition's thread, with a
state of its own (`HelperState`: a `Dynamic_T`, key buffers, a tub and a pot).
Two kinds of pieces:

- **The probe of a hash join** (`vExtern_HashJoinRun`, IndexTree.cpp). The
  stored rows, their slots and their Bloom filter are only read. The pieces
  are the buffers of the joined table (scan) or runs of 256 stored rows
  (replay). A walk of the index has no pieces.
- **The buffers that arrive at a stage** (`StageArrivals`): table buffers of a
  scan or buffers of rows from the stage before. The partition's thread keeps
  taking buffers from its input, puts them in a short queue while helpers come
  for them, and runs the others itself. The first two buffers are always its
  own. Not for a hash join, which stores the rows that arrive.

At the end of the rows the partition's thread empties the queue, waits for the
helpers and takes over what they made: buffers of rows, and groups.

### Groups

Each thread groups for itself. `vExtern_GbyMerge` then moves the groups of a
helper into the table of the partition's thread: a group it does not have is
taken as it is (the memory changes hands), the others are merged cell by cell
by a function generated from the stage's aggregates
(`CombinedSrc::bStageHelp`): SUM and COUNT. AVG is a SUM and a COUNT here. The
one row of an aggregate without GROUP BY is merged the same way.

A DECIMAL sum past the mantissa keeps the digits that do not fit beside its
cell, in a table by thread (MathMacros.h). A state that goes on in another
thread takes that table along, and a merge adds the rests of the merged cells.
The partition's own state does the same (`Dynamic::vSumRest`): with helpers
its operator waits for input more often and goes on in another engine thread,
and 28 of 485 runs of a `sum_charge` on four partitions were one unit off in
the last digit before this.

A merge costs about 0.3 us for each group of a helper when the table is large,
on the partition's thread. With many small groups that is what the helper
saved, or more: Q18 S01 at SF100 makes 150 million groups of four rows, and
with helpers the query took 1733 ms instead of 1265. So a helper looks at what
it has after each buffer: from 16384 groups on, when the keys already repeat
(three rows for two groups) and its time is below 1 us for each group, the
stage is labelled (`STAGEHELP::bLabel`), and no partition of the node and no
later run of the same code on the same data asks for help again. The label is measured, not estimated: the
optimiser's count of distinct values comes from a sample, and the sample of a
clustered key such as `l_orderkey` is far too low.

### Short stages

A stage asks for help only after 3 ms of its own work in the partition. At
SF100 Q20 S03 had 20,000 rows a partition: its helpers worked 1963 ms to save
194, and the query went from 355 to 391 ms.

### Which stages

`Stencil::eSynthesise` marks a stage when

- its operators keep nothing from row to row except a GROUP BY or an aggregate
  at its end. A stage with a sort, LIMIT, TOP or ordered aggregate is run by
  its own thread only;
- the order of its rows does not matter: several threads do not keep it. The
  stage groups, or a later stage groups, sorts or aggregates before anything
  could see the order;
- its aggregates can be merged. MIN, MAX and groups kept in a tree cannot (not
  written, not a matter of principle).

### Locks

The engine keeps the list of the locks a task holds with the task, for one
thread. A helper runs for the job and the operator of the partition's task
(`Task::vHelpTask`) but stays out of those lists (`Task::bHelping`,
`AM::LOCK`).

### Errors

An error in a helper ends the pieces; the partition's thread reports it as its
own. When a query is cancelled the operator's state goes, which first closes
the queue, frees its buffers and waits for the helpers.

## Measured locally

SF1, one node, one partition, two cores: the time of the partition's own
thread in the stage, ms, results identical.

| stage | alone | with a helper |
|---|---|---|
| Q09 S05 | 97 | 50 |
| Q09 S06 | 58 | 36 to 43 |
| Q01 S01 | 157 | 62 |
| Q18 S01 | 190 | 149 |
| Q13 S02 | 103 | 80 |
| Q19 S02 | 58 | 31 |

Two cores of their own are the best case.

## Measured at SF100

Two r6a.12xlarge, 24 partitions each, best of three, ms, before the rule for
many small groups:

| query | alone | with helpers |
|---|---|---|
| Q01 | 703 | 425 |
| Q13 | 1079 | 880 |
| Q19 | 396 | 314 |
| Q21 | 969 | 828 |
| Q18 | 1265 | 1733 |

Q18 with the rule has not been measured at SF100 yet.

## Switch

Job tag `/optimiser_off_stage_helpers`. The line `stageTime` of `/stageTimes`
ends with the helpers that came and their time.

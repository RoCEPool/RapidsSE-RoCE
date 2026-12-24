# Freeing a stage's hash tables behind the query

## What was measured

TPC-H SF100, two r6a.12xlarge, 2 x 24 partitions, 2026-12-23, with the single end cascade
(doc/design/pipeline-single-end.md) in place. From the last stage call of a node to the last
operator of that node telling the job that it was done:

| Query | ms |
|---|---:|
| Q09 | 553 |
| Q18 | 483 |
| the other queries in the log | 8 to 52 |

The operators that were late were the `dynamic` operators of the stages that hold large hash
tables: S01 of Q18 (GROUP BY l_orderkey, 3.1 million groups a partition) and S05 and S06 of
Q09 (the rows stored in front of lineitem and of orders, 4.35 million a partition in S05).
They came one after the other, 30 to 100 ms apart. Each frees its tables before it
acknowledges; the tables are plain heap memory of hundreds of megabytes, giving it back unmaps
it, and the kernel unmaps for one thread of a process at a time.

Locally, one partition holding all of SF1 (1.5 million groups for Q18): 18.5 ms to free the
hash table of one partition, 24.7 ms from the last stage call to the end of the execution.

## What is done

Nothing reads those tables once the stage has ended, so the query does not wait for their
memory. `vExtern_GbyHashFreeDeferred` and `vExtern_HashJoinFreeDeferred` (IndexTree.cpp) hand
the table of groups and the stored rows of a hash join to one thread of the node, which frees
them. With more than 4096 tables waiting they are freed in place, so that the memory of a
node cannot pile up behind that thread. `SE_DEFER_FREE=0` or the job tag
`/optimiser_off_defer_free`: in place, as before.

Local, one partition holding all of SF1, median of seven, in place against deferred: Q18 from
the last stage call to the end 24.7 to 7.5 ms, execution 644.9 to 580.4 ms.

## Measuring it

`/stageTimes` writes `stageFree` (what the destructor of a stage's code spent on the join
tables it shares with the node, its tree of groups and its hash tables) and `opFree` (an
operator's tub, pot or dynamic that took 0.2 ms or more to free). `aws/ab_scale.py` now runs
its stage run with `/phaseTimes` too and reports, per query and build, the time from
"executing" to the first stage call, from the last stage call to "executed", and the freeing;
and for the timed runs (five by default at scale) the median and the range, with a mark when
the runs of the two builds overlap: the best of three runs of Q01 moved by 12% between two
days on the same code.

## Not measured yet

SF100 on two machines, including whether the freeing that now runs behind a query slows the
start of the next one.

# Repartitioned GROUP BY: hash cast on a key, then group in the partitions

## Problem

A GROUP BY runs in three steps. Each partition groups its own rows, each node
merges the groups of its partitions (one thread), and the origin merges the
groups of the nodes (one thread). When the stream is partitioned on a column
the GROUP BY groups by, the groups of the partitions are already final and
`Card_Deck::bLocalise_gbyAgg` drops the two merges. Otherwise every group goes
through the node and the origin.

TPC-H Q10 at SF100 on two nodes (48 partitions) showed what that costs. The
eager aggregation (doc/design/eager-aggregation.md) groups lineitem by
`o_custkey` first. The stream is partitioned on `l_orderkey` there, so about
3.8 million groups were merged on each node and again at the origin, and the
origin then broadcast all of them to the 48 partitions for the join of
customer, where each partition kept the 1/48 it holds. The outer GROUP BY (by
the customer's columns) was merged at the node and the origin once more. Q10
took 19.8 s against DuckDB's 0.69 s.

The plan of the CI cluster job (two nodes, SF2) shows the shape:

```
S02 partitions: IndexJoin lineitem | Filter | Project | GbyAgg (by o_custkey)
S03 nodes:      GbyAgg (merge)
S04 origin:     GbyAgg (merge)                     next broadcast
S05 partitions: IndexJoin customer (on eagg_k0)    -- 4x the rows: one copy per partition
S07 partitions: GbyAgg (by c_custkey, ...)
S08 nodes:      GbyAgg (merge)
S09 origin:     GbyAgg (merge)
```

DuckDB partitions the groups of a large aggregate by the hash of the key and
finishes each partition in its own thread (the radix-partitioned hash
aggregate).

## Change

`Card_Deck::bRepartition_gbyAgg` (run-time optimiser, after
`bLocalise_gbyAgg`): a GROUP BY in the partitions, followed by its node and
origin merges (`bMergesGroupsOf`), whose stream is not partitioned on its keys,
gets a hash cast on one of its keys in front of it. All the rows of a group
then reach one partition, its groups there are final, and the merges go.

- The key: an integer column of a table (a hash cast is made from the row in
  front, `Card_Hash::pDerive`), not of a replicated table, found in the
  arriving row.
- Only for many groups: at least 64 distinct values of the key column per
  partition (`STORE::nColumnDistinct`). A GROUP BY with few groups leaves each
  partition as a handful of rows that the merges take no time over; the hash
  cast would send every row.
- Not when the ORDER BY relies on the key order of the origin's merge: the
  run-time optimiser cut the sort for it (`XF_Optimise_Cut_sort` marks the
  GROUP BY with `P_OrderKept`). This applies to `bLocalise_gbyAgg` too, which
  had dropped such merges and returned the groups unordered.
- `Card_Stage` starts a stage at the GROUP BY; `vAddStageCasts` makes the cast
  in front of it a hash cast on the key.
- The stream is then partitioned on that key, and on the column the GROUP BY
  emits for it, by name. A join behind it on that column, to a table
  partitioned on the joined column, needs no cast (`eAddStageCast_toPrev_cast`):
  the eager aggregation's `eagg_k0` joined to `c_custkey` is no longer
  broadcast.
- `bLocalise_gbyAgg` now looks on behind a GROUP BY whose groups are final, so
  the outer GROUP BY of Q10 (on `c_custkey`, behind the join of customer) is
  made local in the same way. `XF.cpp` alternates the two, one GROUP BY at a
  time.

Q10 becomes:

```
S02 partitions: IndexJoin lineitem | Filter | Project | Hash o_custkey   next hashcast
S03 partitions: GbyAgg (by o_custkey, final)
S04 partitions: IndexJoin customer (on eagg_k0, in its own partition)
S05 partitions: IndexJoin nation
S06 partitions: GbyAgg (by c_custkey, ..., final) | Sort | Limit 20
... nodes and origin: Sort | Limit 20 of 20 rows per partition
```

## The ORDER BY ... LIMIT behind the groups

The planner gives a sort of partitioned rows three levels (partitions, nodes,
origin, each keeping the first n rows). A sort behind a GROUP BY whose groups
end at the origin gets one level, at the origin. Once the merges are gone the
groups are final in the partitions, and on two nodes that one sort got all of
them: TPC-H Q10 at SF100 sorted 3.9 million groups at the origin in one thread
(9.8 s) to keep 20. `Card_Deck::bTopN_toPartitions` puts a copy of the sort and
of the limit in the partitions in front of them, so the origin sorts n rows per
partition (DuckDB's parallel top-N does the same). On the free two-node CI
cluster at SF2, Q10: 174 ms -> 129 ms, the same rows as DuckDB. Ties at the
n-th row may keep another of the tied rows, as any top-n may.

## Switch and tests

- Job tag `/optimiser_off_repart_gbyagg` leaves the merges (and the old local
  check, which stops at the first GROUP BY).
- Job tag `/optimiser_off_topn_partitions` leaves the sort at the origin only.
- Job tag `/repart_gbyagg_any` repartitions at any number of groups, for tests
  on small tables.
- `Regression/repartGbyAgg.test`: a GROUP BY on a column that is not the
  partition column with ORDER BY and LIMIT, with HAVING, every group counted,
  and the shape of Q10 with and without the switch. Expected rows computed from
  the data files with a Python script, independently of RapidsSE.

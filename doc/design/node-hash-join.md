# The rows of a broadcast to a hash join, stored once a node

## What was measured

TPC-H Q09 at SF100 on two nodes of 24 partitions (2026-12-24, main after #115),
2.74 s where DuckDB takes 1.70 s on one of the machines. The plan starts from
part and partsupp and broadcasts their 4.35 million rows to the stage that
joins lineitem through `l_partkey`. Every partition, from the node log:

| from | to | what the partition does |
|---|---|---|
| 0 | 0.31 s | the joins of part and partsupp |
| 0.31 s | 1.05 s | takes the 4.35 million rows and stores them |
| 1.05 s | 1.95 s | makes its table of them and scans its 12.5 million rows of lineitem |
| 1.95 s | 2.74 s | the join with orders |

DuckDB's profile of the same statement, its operator times divided by its 48
threads: the table of the 4.35 million rows 0.02 s, the scan of lineitem with
its probe 0.82 s, the join with orders 0.63 s.

The scan is level with DuckDB's. The 0.74 s in front of it are not in DuckDB
at all: it makes one table that all its threads probe. Here the node handed
each of its 24 partitions a copy of every buffer, and each partition copied
the rows again into its own store: 209 million stored rows for 4.35 million.

## What is built

`IndexTree.cpp`, `NodeJoin`: one store of the rows a node, for a stage that
starts with a hash join and is sent its rows by broadcast.

- **Storing.** Where the node hands a broadcast buffer to its partitions
  (`Steps_Parcel.cpp` for a buffer from another node, `Parcel.cpp` for one of
  this node), `bExtern_BroadcastOnce` copies its rows into the store, in the
  layout of a stored row of a hash join, and no partition gets the buffer.
  The thread that brings the buffer does it (a partition of this node, or the
  reader of a connection); each takes one of 64 lists, so they do not wait for
  each other.
- **The table.** A partition's rows have ended when the marker of every sender
  has come, and a sender's marker comes behind its buffers
  (`node-data-connections.md`): by then all rows are in the store. The stage's
  end-of-rows code calls `vExtern_HashJoinNodeAttach`; the first partition to
  get there links the lists and makes the slots and the Bloom filter, the
  others wait for it in the call. Each partition then has a `HashJoin` of its
  own that holds what its probe needs (its scan of the key column, its hits)
  and reads the rows, slots and filter of the node's store.
- **A large table is made by several threads** (`HashJoin::vBuildParallel`,
  from 200,000 rows: half the processors, at most 16; the other partitions of
  the node are waiting meanwhile). The slots are cut into as many ranges;
  the threads first sort the rows by the range of their slot, then each puts
  the rows of its range in, alone in it. A row that finds no place up to the
  end of its range is put in at the end by one thread. The filter is set the
  same way, range by range. The slots are zeroed memory from `calloc`, so
  their pages are made by the threads that fill them. `SE_NODE_JOIN_THREADS`
  in the environment of the node: that many threads for any number of rows
  (tests), 1: always one.
- **The probe** is the partition's own, as before: a scan of the key column,
  a walk of the index, or a lookup of every stored row, by the rows stored
  and the entries of its index. With lookups, the keys that are not in the
  partition are left out by the test of the partition's keys, which each
  partition used to make when a row arrived.
- **A partition that got no row** has not run its handler when its rows end:
  the initialisation of the join (the lookup of the index, the join hash),
  which a first row runs, is repeated in the end-of-rows code of a stage
  whose rows the node stores.
- **Freeing.** The store goes when the last partition's `HashJoin` goes and
  the stage has gone, behind the query (`defer-free.md`).

## Which stages

The weaver marks them: the last argument of `dynamic keyed <table> <index>
<column> <columns> <string columns> <once>` (`Weaver::vDynamic`).

- The stage's code must be a hash join: one join, inner, the first operator,
  on one integer key that is a column of the arriving rows, and nothing behind
  it in the stage that needs the arriving order (the conditions of
  `CombinedSrc::bHashJoinEligible`, on the operators of the stage). If the
  code of a marked stage is not a hash join after all, its rows would be
  lost: the stage then fails with an internal error
  (`Dynamic[].nodeJoinMissed@` in `OP_dynamic.sen`).
- The joined table has at least a million rows a partition. With a smaller
  one the join hash of the index fits the cache, the hash join stores no rows
  and joins each as it arrives; that stays.
- A stage that can go by key (`bExtern_BroadcastKeyed`: every key in one
  partition of the node) goes by key, as before.

Job tags: `/optimiser_off_hash_join_node` (every partition stores its rows),
`/hash_join_node_any` (a table of any size, for tests). Under `/stageTimes`
or `/hash_join_trace` the node writes, when the stage goes, the rows and
buffers stored, the time that took and the time the table took.

## Measured locally

Two cores, so the times say little about 48; the handler work does.

Two nodes of six partitions, SF1, `/hash_join_node_any` against
`/optimiser_off_hash_join_node`, median of seven runs each, interleaved,
execution in ms:

| Q08 | Q09 | Q11 | Q17 | Q19 | Q20 | Q21 | sum |
|---|---|---|---|---|---|---|---|
| 77.2 -> 74.8 | 293.4 -> 220.0 | 36.8 -> 33.2 | 46.6 -> 48.0 | 73.8 -> 64.2 | 75.7 -> 73.9 | 154.9 -> 159.9 | 758.4 -> 674.0 (-11%) |

`select count(*), sum(l_quantity), sum(ps_availqty) from partsupp, lineitem
where ps_partkey = l_partkey and ps_suppkey = l_suppkey` on two nodes of two
partitions (800,000 rows broadcast to lineitem): handler time of the join
stage 3215 -> 2563 ms, its end at 852 -> 714 ms; the node stores the 800,000
rows in 25 to 30 ms and makes the table in 31 ms.

**Not measured at SF100.** There a node has 24 partitions, not two or six.

## Test

`Regression/nodeHashJoin.test`: a join through an index whose keys are in
several partitions, with strings, NULL strings, NULL keys and keys without a
match on both sides; each way to probe; a filter on each side; few rows and
none; a statement that fails behind the join. Expected rows from SQLite.

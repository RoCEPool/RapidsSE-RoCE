# Lazy indexes: joins without building the index

Status: on by default since 5 December 2026; `SE_INDEX_LAZY=0` in the environment of
the node fills every index at the append, as before. CI job `eager` runs the 22 queries
that way.

Measured before the switch (SF1, two cores, two partitions, three runs of each,
interleaved, `tests/tpch_sf1_correctness` with the load timed statement by
statement): load 18.7 s eager, 5.4 s lazy (lineitem 14.3 s, 3.2 s); 22/22 in every
run; 22-query engine time 1623 ms (1560-1814) eager, 1665 ms (1657-1776) lazy, the
ranges overlapping; one index filled (`customer.IxC_CUSTKEY`, an ordered walk).
Two nodes on one host, one partition each: 22/22, load 23.6 s eager, 8.1 s lazy.

## Why

TPC-H SF100 on 96 cores (2 December): RapidsSE loaded in 397.6 s, DuckDB in
28.8 s. Stack samples of the load show no thread waiting on a lock. The time is
the indexes: every appended row is put into each index of its table, one
skip-list insert per row and index, with keys in no order. On SF1:

| schema | load | shared memory after the load |
|---|---|---|
| the 16 indexes of `schema.sql` | 20.8 s | 2.30 GB |
| no index | 7.6 s | 1.26 GB |

DuckDB builds no index for TPC-H. Its joins are hash joins: the hash table is
made from a scan of the build side when the query runs, and what the build
found (min/max, an IN list, a Bloom filter) is pushed into the scan of the
probe side. RapidsSE cannot simply drop the indexes: the optimiser forms joins
from them (`EC_MISSING_JOIN_INDEX` without one) and the generated code of a
join positions an index.

## What this step does

The index stays in the catalogue, so plans are what they were. Its tree is not
filled by the load:

- **Append** (`TablePtn::vInsertIndexEntries`, `bIndexDeferAppend`): the rows of
  the buffer are counted in `IndexTree::m_nDeferred`, not inserted.
  `nEntriesNow()` answers with that count. `create index` on a table that has
  rows does the same; `compactidx` leaves such an index alone.
- **Join hash from the column** (`pJoinHashBuildScan`): the join hash of an
  integer-key index (doc/design/join-hash.md: key -> range of row references,
  kept between queries) is made from the key column in the column cache
  instead of a walk of the tree. A join that positions the index by key then
  never touches the tree. This is the hash table of a hash join, built by a
  scan, as in DuckDB; unlike DuckDB's it is kept until the table changes.
- **Statistics and key sets from the column**: `Index::nEstKeyFanOut`
  (`nDeferredFanOut`: the rows per key among the smallest keys, the same number
  the walk of the first entries gives), `bColumnKeysUnique` and the partition
  directory (`vForEachIndexKey`).
- **Everything else fills the tree first, once** (`IndexTree::vReady` in the
  read primitives: `aIndexBegin`, `aFindEntry*`, `pPositionH0Buffer_*`): a
  range position, an ordered walk, a general key, a delete. The tree is filled
  from the buffers of the partition (`CrwTablePtn::bPopulateIndexTree`) and the
  index is an ordinary one from then on. `SE_INDEX_LAZY_TRACE=1` prints which
  index was filled and for what.

## Measured (SF1, two cores, two partitions)

| | eager | lazy |
|---|---|---|
| Load | 20.8 s | 8.0 s |
| Shared memory after the load | 2.30 GB | 1.27 GB |
| 22 queries, same rows | | yes |
| 22 queries, engine time, best of 3 | 1751 ms | 1880 ms |
| 22 queries, first execution, wall | 22.2 s | 25.8 s |
| Memory after the queries (shared + heap) | 4.31 GB | 3.49 GB |

Of the 16 indexes, 15 were never filled. `customer.IxC_CUSTKEY` was filled by
one query for an ordered walk.

## The first statement on a table after the load

The optimiser asks `Index::nEstKeyFanOut` for every index of every table a
statement reads, even `select count(*)`. With a tree that is a walk of the
first entries; for a lazy index it is a read of the whole key column of the
partition (the smallest keys need all of them). The first statement after the
load paid that for each index in turn: a pass over all the rows that decoded
every column of every row, for one column, then pairs of key and row reference
for every row. On the MacBook VM (SF5, one node) the first `count(*)` of
lineitem took 17.6 s against 5.0 s with the indexes built at the load.

Now (SF1, two cores, two partitions, first `count(*)` after the load):

| | eager | lazy before | lazy now |
|---|---:|---:|---:|
| Load | 19.4 s | 4.5 s | 4.0-4.3 s |
| lineitem: wall (client 0.5 s) | 0.57 s | 2.4 s | 1.0 s |
| lineitem: optimise | 4 ms | 1760-1856 ms | 273-337 ms |
| orders: optimise | 3 ms | 403-424 ms | 76-80 ms |

- The key columns of all the lazy integer indexes of the partition are decoded
  in one pass (`nDeferredFanOut`; `SE_INDEX_LAZY_ONEPASS=0`: a pass per index).
- A row is decoded column after column; the column cache stops after the last
  column it wants (`vDecodeCols`, `RowInflator::vInflate_FirstColumns_into_RowSingle`;
  `SE_COLCACHE_FIRSTCOLS=0`: every column). lineitem's three keys are its
  first three columns. This holds for every column the cache builds, not only
  keys.
- The fan-out takes the keys alone from the cached column, without the row
  references the join hash needs.

The estimate is the same number as before (the same smallest keys). What is
left is the decoding of the key columns once, which the first join on them
needs anyway.

## Not done yet

- The join hash of a partition is made by one thread, the first stage that
  asks. DuckDB partitions the build and makes it on all threads.
- Nothing is pushed from the build into the scan of the probe side except in
  the scanning hash join (its Bloom filter).
- A join hash for a key with many rows a key apart (lineitem by `l_partkey`)
  is now always used when the index is lazy; with a tree the scanning hash
  join was preferred there. To be measured per query.
- Deletes and updates fill the tree. A table that is loaded and updated gains
  nothing.
- Several nodes: not tested.

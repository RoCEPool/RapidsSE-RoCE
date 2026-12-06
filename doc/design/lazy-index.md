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

## Which side is hashed (after the SF100 run of 5 December)

The join hash of a lazy index was made for every integer-key join and kept
within a budget of 2 GB a node. At SF100 on two nodes the budget refused all of
them (one partition of lineitem is 0.3 GB, a node has 24), and the joins then
filled the trees after all (Q17 and Q21: about 70 s the first time). Now:

| joined partition | the stage can run the scanning hash join | what is hashed |
|---|---|---|
| small (its hash fits 16 MB) | either | the joined partition, from its key column; arriving rows probe it as they come |
| large | yes (inner join, first join of its handler) | the arriving rows; the key column of the joined table is scanned. No join hash, no tree. |
| large | no (outer, semi, anti join; a join behind another) | the joined partition, from its key column |

There is no budget any more. What stays between queries: the small hashes
(at most 16 MB each) and the large ones of the third row. `SE_JOINHASH_KEEP`:
`2` (default) keep what is made, `1` keep only the large ones, `0` keep none.
Keeping none costs 48% on the 22 queries at SF1 (Q04, Q21, Q22 and Q13 make
the hash of lineitem or orders again each time); the way to make the third row
temporary is to give semi, anti and outer joins the scanning hash join, which
is not done yet.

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

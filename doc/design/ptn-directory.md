# Partition directory: joins on a unique key that is not the partition key

## Problem

A join looks the arriving row's column up in an index of the joined table.
When the table is partitioned by that column, the row goes to the one
partition that can hold its key (hash cast). When it is partitioned by
another column, the row may match in any partition, so it went to all of
them (broadcast).

TPC-H Q09 joins about 320 thousand lineitem rows to `orders` by `o_orderkey`,
and `orders` is partitioned by `o_custkey`. With four partitions every
partition stored all 320 thousand rows (a hash join), built its hash table
over them and scanned its own orders against it. Stack samples put about a
quarter of the query in that build and an eighth in sending the copies.

Broadcast also forced a refusal of outer, semi and anti joins in that
position (`EC_NOT_IMPLEMENTED`): whether a row has a match is a fact about
all partitions together, and each partition only answers for its own rows.

## Design

`o_orderkey` is unique. Each key is in exactly one partition, so the row only
has to reach that one partition.

- **The directory** (`IndexTree.cpp`, `STORE::iPtnDirectory`): for an integer
  index of one column on a table that lives in this process (a grid of one
  node), it maps each key to the logical partition that holds it. Keys that
  are close together take a byte each in an array; sparse keys go in a hash
  map. If any key is in two partitions there is no directory.
- **Plan time** (`Card_Deck::eAddStageCast_toPrev_cast`): where the stage cast
  would be a broadcast, the join's index has a directory, and the arriving
  column is an integer, the cast becomes a hash cast. The new hash card
  carries the directory number (`P_PtnDir`). The number travels through
  `ColHsh::m_iPtnDir` into the code of the sending pot.
- **Run time** (`vExtern_PotAllotRowPdsDir`): the pot puts each row in the
  buffer of the partition that holds its key
  (`iExtern_PtnDirectoryLookup`). A key the table does not have goes where its
  hash says: no partition has it.

All the matches of a row are in the partition it reaches. Inner, outer, semi
and anti joins are therefore right, and the refusal no longer applies when a
directory exists.

## Validity

A directory belongs to the table data epoch (`STORE::iColCacheDataEpoch`). Any
change to table data or the catalogue moves the epoch, and the next lookup or
plan rebuilds the directory. Statements are compiled again when the epoch
moves (`Steps_SqlCompiler.cpp`), so a plan never outlives its directory.

A lookup keeps the directory and its epoch per thread, and reads it only
while the epoch holds. A directory that has been replaced is freed one
replacement later. Dropping a table forgets its directories
(`vPtnDirectoryForget`).

If the data changes during a query so that a key ends up in two partitions,
the lookup returns -1 and the row goes by hash. This is the same
concurrency exposure the other plan-time caches have.

## Cost

Each directory is built once per epoch. It walks the index of every
partition: about 1.5 million entries for `orders` at SF1. The array takes a
byte per key in the range, about 6 MB for `o_orderkey`.

## Switch and tests

- Job tag `/optimiser_off_ptn_directory` broadcasts as before.
- `Regression/ptnDirectory.test` covers inner, semi, anti and outer joins on a
  unique key that is not the partition key, with and without the tag. It then
  loads a key into more than one partition: the join broadcasts again, and the
  outer join is refused again.

## More than one node: a broadcast that goes by key

With more than one node no node knows the keys of the others, so the plan
keeps the broadcast. Every node still gets each buffer once, and handed a
copy to each of its partitions: with 48 partitions 47 copies of every row
were made, given to a handler and dropped there.

Where a node hands a buffer to its partitions (`Parcel::vPipeBufferViaQueues`
for its own buffers, `RV_ALL_PTNS` in `Steps_Parcel.cpp` for those of another
node), `bExtern_BroadcastKeyed` (IndexTree.cpp) now copies each row into a
buffer for the one partition of this node that holds its key. It uses a
directory of the node's own partitions (`iPtnDirectoryLocal`). A row whose
key the node does not have is dropped: its join would find nothing. A key
may be on two nodes; each node then serves its own partition.

The weaver marks the stages this applies to: the first operator is an inner
index join by one integer key that is a column of the arriving rows. It
writes `dynamic keyed <table> <index> <column> <columns> <string columns>`
(`Weaver::vDynamic`). A stage whose keys are in more than one partition of a
node (lineitem by `l_partkey`) has no directory and is broadcast as before,
and so is any buffer that arrives while the directory does not hold.

The directory is a byte per key of the range while the range is under 4 GB
and at most 64 bytes per key, else a hash map. For `o_orderkey` at SF100 on
two nodes that is 600 MB a node.

Measured on two nodes at SF0.1, rows that reach the join with orders:

| partitions per node | Q9 broadcast | Q9 by key |
|---|---|---|
| 2 | 257,280 | 64,320 |
| 6 | 771,840 | 64,320 |

- Job tag `/optimiser_off_broadcast_keyed` broadcasts to every partition.
- `Regression/broadcastKeyed.test` runs five joins by the directory, by key,
  by key with the rows stored by the hash join, and as a broadcast; the rows
  that arrive have NULL keys, keys the table does not have, strings and NULL
  strings.

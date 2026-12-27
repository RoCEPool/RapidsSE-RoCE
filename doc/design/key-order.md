# Tables stored in the order of a key

A load keeps the order of its file. TPC-H lineitem and orders come sorted by the order key, so the
rows of a key are next to each other, and ascending runs of the key column can be used as they are.
(They are not one run a partition: a load fills several buffers in turn, so the ranges of the buffers
overlap.) Two things use it.

## Groups leave after their buffer (`IndexTree.cpp`, `bGbyEarly`)

A GROUP BY in the stage of a table scan kept every group until the last row. Q18 at SF100 has 6
million groups a partition: a table of 500 MB, 86 ns a row, and no idle thread could help, because its
groups would have had to be merged one by one.

For each key column a list is kept of the keys that are in more than one buffer of the table
partition (once per data epoch, by a radix sort of the keys). Any other group is complete when its buffer has been read: it goes
through the end-of-rows code of the stage at once, and its memory is used for the next buffer. The
table stays in the cache and helpers have next to nothing to merge.

Used for a key that is a column of the scanned table, where idle threads may help with the stage
(SUM and COUNT, order of the groups of no matter). Job tag `/optimiser_off_gby_early`: not.

## Lookups without a hash table (`IndexTree.cpp`, `JoinParts`)

The join hash of an index takes 24 bytes a row, and all of them together may take 2 GB. At SF100
lineitem alone needs 14 GB: the first partitions to ask had one, the others filled the index tree
(minutes on the first Q21, 100 GB) and descended it for each row, 4.8 us a row.

When the join hashes of a table would take more than half the budget, and the table is stored in the
order of the key, the index is given a list of parts instead (first key, last key, address of the
cached cells): less than a byte a row. A key is looked for in the parts that may have it, from the
part of the key before.

- Rows that arrive in the order of the key too are joined as they come; none are stored for a hash
  join. Not where the node has more threads than partitions: the others can look stored rows up, and
  cannot help with rows joined as they come. Job tag `/optimiser_off_join_near`: always stored.
- `SE_JOIN_PARTS=0` in the environment of the node: never parts; `1`: for a table of any size.
  `SE_JOINHASH_MB`: the budget, for tests.

An index tree is no longer filled for a join hash that does not fit. A hash join that scans the key
column needs neither. The first lookup of a key makes the join hash all the same, over the budget: the
tree in its place takes several times the memory and the time.

# Hash joins

- A left outer join with a GROUP BY behind it may be a hash join: the scan marks the stored rows it has
  joined, the others come out with NULLs at the end. Job tag `/optimiser_off_hash_join_outer`.
- When its joined rows are only counted (Q13), the scan counts in the stored row and no group is looked
  up for them. Job tag `/optimiser_off_hash_join_count`.
- When the filter behind a hash join has a second equality with a column of the joined table (Q09:
  `ps_suppkey = l_suppkey`), the stored rows are hashed by both. Job tag
  `/optimiser_off_hash_join_pair`.
- Few stored rows may still find many rows of the joined table (Q21: the suppliers of one nation in
  lineitem). A sample of 2048 cells of its key column tells: when one row in 50 has a match, the column
  is scanned, instead of looking each stored row up and reading what it finds at random places. Job tag
  `/optimiser_off_hash_join_sample`: only the number of stored rows counts.
- Stored rows that came in the order of the key, as the joined table is stored, are looked up one after
  the other, each next to the one before; no hash table is made and nothing is scanned (Q09's join to
  orders on two nodes). The table gets a list of parts for it if it has none. Job tag
  `/optimiser_off_hash_join_near`: the hash table and the scan.
- The Bloom filter of the stored rows has the three bits of a key in one word: one cache miss.

# DISTINCT

A GROUP BY without aggregates, whose groups may leave in any order, hands each new group on behind the
buffer that made it (Q16), so the stage behind it need not wait for the last row. Job tag
`/optimiser_off_gby_distinct`: at the end.

# Join filters (Bloom filters pushed down to an earlier join)

## The case

TPC-H Q09 at SF100 (two nodes, 48 partitions), plan of the optimiser:

| Stage | Does | Rows in | Handler time (summed over partitions) |
|---|---|---|---|
| S01 | scan orders, hash cast on o_orderkey | 150 M | 23 s |
| S02 | join lineitem on l_orderkey, hash cast on l_partkey | 150 M -> 600 M | 177 s |
| S03 | join part, filter p_name like '%green%' | 600 M -> 32.6 M | 305 s |
| S06 | join partsupp | 32.6 M | 13 s |

(after #104; before it S06 took 622 s.) 95% of the rows that S02 makes and S03
receives die at the filter of S03. DuckDB builds a hash table on the filtered
part and pushes a filter of its keys into the scan of lineitem (join filter
pushdown), so those rows are never made.

## What is built

- `Stencil::vBloomPlans` (before the code of any stage is made): a stage with
  a join of a table T followed by a filter on T's own columns, whose joined
  column (one integer) a join of another table L brought in, in an earlier
  stage. When L has at least ten times the rows of T and a million (job tag
  `/join_bloom_any`: any sizes, for tests), the join of L gets
  `<column> <code> bloomHas` in its constraint, and the filter on T is noted
  (`STORE::BloomPlan`) with its columns as positions in T. At most eight a
  statement; the first stage must start with a scan. Job tag
  `/optimiser_off_join_bloom`: none.
- `Steps_Optimiser.cpp` (`vBloomStages`): five stages per filter in front of
  the first stage: scan T, the filter, project the key, broadcast to every
  partition; `filter "$1 <code> bloomAdd"` (puts the key in the node's filter,
  keeps no row); count, sum on the nodes and at the origin, then one row
  broadcast. They are optimised as written (as `/optimise_passthru`) and put
  into the texts of the statement. The first scan of the statement is
  `scan <table> after the rows of R<nn>` (`OP_scan.sen`): it starts when
  every partition has put its keys in.
- `IndexTree.cpp`: one Bloom filter per job, filter and node; three bits a
  key in one 64-bit word; the size and the limit come from the generated code
  (`<code>`), so every node makes the same filter. A filter that got more than
  half the rows of T keys lets every row pass. A test of a filter that was
  never made lets the row pass, so the result never has fewer rows than
  without it. Freed with the job.
- Expressions `bloomHas` and `bloomAdd` (`OpSketch.cpp`, `FunctionMacros.h`,
  `Symbol::bIs_Bol_Fn`).

## The filter one table further on

TPC-H Q07 at SF100 (two nodes, 48 partitions): lineitem is joined to the orders
of French and German customers, 14.6 million rows go on to the join of
supplier, and 1.2 million of them (8%) pass `n_name in ('FRANCE', 'GERMANY')`
behind the join of nation. supplier has no filter of its own, so nothing was
planned. When the statement has no filter on T itself, `vBloomPlans` now looks
for a later join of a replicated table R by a column that T brought in, with a
filter on R's columns only behind it, and only joins, filters and projections
in between. The stages in front are then six: scan T for its key and that
column, join R, filter, and on as above. Job tag
`/optimiser_off_join_bloom_chain`: not.

Local SF1, two nodes with two partitions each, Q07, same rows:

| | without | with |
|---|---|---|
| rows to the join of supplier | 148,370 | 11,723 |
| execute, ms | 97 to 100 | 72 to 74 |

With two nodes of six partitions on the same two cores there was no gain (124
to 132 ms without, 131 to 135 with). No other TPC-H query changes. Not
measured at SF100 yet.

## Measured locally (SF1, two nodes, 4 partitions each)

`select count(*), sum(l_extendedprice) from orders, lineitem, part where
o_orderkey = l_orderkey and l_partkey = p_partkey and p_name like '%green%'
and o_orderdate < date '1993-01-01'` (the shape of Q09 at SF100):

| | without | with |
|---|---|---|
| S02 (join lineitem), handler time | 2123 ms | 967 ms |
| S03 (join part), rows / handler time | 1,815,988 / 1606 ms | 96,378 / 129 ms |
| stages that fill the filter | - | 32 ms |
| engine time, best of 3 | 359 ms | 310 ms |

Same rows. The 22 TPC-H queries at SF1 keep their plans (Q09 starts from part
there). Test: `Regression/joinBloom.test`.

## The filter in front of a hash join's lookups

When the join that tests the filter is a hash join in scan mode
(`hash-join.md`), the rows of the joined table were first looked up in the
stored rows and decoded, and only then tested: TPC-H Q09 at SF100 on two nodes
joins lineitem to 3 million stored orders a partition, 600 million rows at
215 ns each (129 s summed over 48 partitions), and the filter of the green
parts keeps 5% of them. `CombinedSrc::vJoinPred` now finds the
`<cell> <code> bloomHas` test in the join's constraint and tells the scan
(`vExtern_HashJoinScanBloom`): the filter is tested on the cached cells of the
buffer, a loop with the filter's words fetched ahead, and only the rows it has
are looked up. Local SF1 (orders, lineitem, part with `/join_bloom_any`): a
partition looks up 48 thousand of its 1.5 million rows, the stage 188 ms ->
111 ms summed over 4 partitions, the same rows.

The bytes `vJoinPred` keeps for a buffer hold what a join filter had, so the
id of a function with a join filter in it also takes a number of the process:
no other statement's function can read them (the 15-bit mark of the statement
in the code alone could repeat).

Job tag `/optimiser_off_hash_join_scan_filter`: lookups first, as before.

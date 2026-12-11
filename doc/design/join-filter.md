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

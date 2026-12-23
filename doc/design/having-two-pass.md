# HAVING against a sum over all the groups: two passes on a large grid

TPC-H Q11:

    select ps_partkey, sum(ps_supplycost * ps_availqty) as value
      from partsupp, supplier, nation where ... n_name = 'GERMANY'
     group by ps_partkey
    having sum(ps_supplycost * ps_availqty) > (select sum(ps_supplycost * ps_availqty) * 0.0001
                                                 from partsupp, supplier, nation where ...)
     order by value desc;

## What was measured

SF100, two r6a.12xlarge, 2 x 24 partitions (2026-12-21): 1035 ms against 66 ms for DuckDB, the
largest ratio of the 22 queries. Of the 1016 ms of execution:

| Stage | Where | Does | Handler time | Ends at |
|---|---|---|---|---|
| S01 to S03 | 48 partitions | nation, supplier, partsupp; groups of the partition | 2.1 s on 48 threads | 72 ms |
| S04 | 2 nodes, one thread each | merges the groups of its partitions | 462 ms | 293 ms |
| S05 | origin, one thread | merges 3.0 million groups, adds them up, emits those that pass | 671 ms | 966 ms |

The statement was rewritten by `having_groups` (Steps_SqlCompiler.cpp): the sub-query is not
run; the groups all go to the origin, which adds them up and filters them in two passes over
its memory. That saved a second pass over the tables on a machine with two cores. With 96
cores the pass costs 72 ms and the one thread at the origin 671 ms.

## What is done

With the sub-query kept the plan is: the sub-query's pass and its sum (one row), a cross join
of that row, the second pass, GROUP BY, HAVING, ORDER BY. DuckDB evaluates the scalar
sub-query first as well and then filters the groups in its threads. Three things kept that
plan from doing the GROUP BY and the HAVING in the partitions:

1. **The key that carries the sub-query's value.** The GROUP BY groups by (value of the
   sub-query, ps_partkey). `bShapeOf` (Card_Deck.cpp) took that first key for a computed
   column, so the node and origin levels did not count as plain merges and stayed. It is a
   key. Switch: `/optimiser_off_scalar_gbyagg`.
2. **"Behind an aggregate".** `bRepartition_gbyAgg` leaves a GROUP BY alone behind another
   aggregate (few rows). Behind the cross join of a scalar sub-query the rows are those of
   scans and joins again. Same switch.
3. **A hash cast to where the rows are.** ps_partkey is the partition column of partsupp,
   the table joined last, so the rows of a key are in one partition already. The merges go
   without a hash cast. Switch: `/optimiser_off_gbyagg_there` (hash cast, as before).

Which plan: `bHavingTwoPass` (Steps_SqlCompiler.cpp) keeps the sub-query when the grid has at
least 16 partitions and the GROUP BY is on one integer column of a table with about 8 million
distinct values or more (the count of a 64K sample, scaled by the rows of the table when the
sample holds each value several times: 20.6 million for ps_partkey at SF100, 206 thousand at
SF1). Otherwise the groups are kept in memory as before. `/having_two_pass`: always;
`/optimiser_off_having_two_pass`: never.

The stages of Q11 with two passes (two nodes of two partitions):

    S01-S03  partitions   nation, supplier, partsupp           (the sub-query)
    S04-S06  partitions, nodes, origin   its sum
    S07      origin       * 0.0001
    S08-S11  partitions   cross join of that row, nation, supplier, partsupp, GROUP BY
    S12      partitions   HAVING
    S13      origin       ORDER BY

## Measured locally

Two nodes of two partitions, SF1, two cores, median of seven: groups in memory 30.5 ms, two
passes 45.1 ms (53.5 ms before the three changes above). The rule keeps the groups in memory
there. The plans of the 22 queries are the same with the new switches off and on; rows as
before; `/having_two_pass` gives the reference rows of Q11.

## Not measured yet

SF100 on two machines, where the rule takes the two passes. Expected from the stage times
above: two passes of about 72 ms, the groups and the HAVING on 48 threads, a sort of the rows
that pass; 0.3 to 0.4 s against 1.0 s.

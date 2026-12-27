# The best N rows

TPC-H Q10 at SF100 (two nodes, 48 partitions, 996 ms, DuckDB 727): the revenue
of 3.9 million customers is known after a third of the query. Then customer and
nation are joined for five more columns, the rows are grouped again by seven
columns, sorted, and 20 are left. Those stages took the last 570 ms.

## A sort with a limit keeps N rows

A sort put every row into the sorted tree with all its columns, and the limit
took the first N at the end. With `limit N` right behind the sort, the
generated code now asks `iExtern_SortKeep` (IndexTree.cpp) once the key of a
row is made: it holds the N best keys so far, the worst on top of a heap, and
says no to a row that comes after that one. A row with an equal key is kept, so
the rows that come out are the same as before. A single descending integer key
that the tree would hold in ascending order is left alone. Job tag
`/optimiser_off_sort_keep`: every row.

## The best N groups before the wide columns

`Stencil::vTopLatePlan` looks for

- A: a GROUP BY of one integer key k, its rows hash cast on k,
- J: joins by one key each, the first of a partitioned table by k,
- B: a GROUP BY with k, or the column joined to it, among its keys,
- S: a sort by one sum, min or max of a column y of A, and a limit N.

and puts stages between A and J: the same joins for their keys only, a count of
the rows of each k, the best N by y in each partition and then of all, and a
broadcast of those rows to J. J, B and S are not changed.

No key has to be unique or to have a partner:

- a row of A without a partner is dropped by the joins of the keys too;
- a k with one row is one group of B, and its value is y;
- a k with more rows may be several groups, or a multiple of y. All such k go
  on, sorted in front, and do not count for the limit (`limitMore`).

Only when the first joined table has 100,000 rows or more (`/topn_late_any`:
any). Job tag `/optimiser_off_topn_late`: not. The stages are written as a
pipeline statement and woven like those of the join filters
(Steps_Optimiser.cpp); their names start with T.

## Measured locally

SF1, two nodes with two partitions each on 2 cores, Q10, same rows, thread ms
of all partitions:

| | before | sort keeps N | and the best N first |
|---|---|---|---|
| joins, second GROUP BY (S04 to S06) | 117 | 117 | 1 |
| sort in the partitions (S07) | 102 | 2 | 0 |
| new stages (T02 to T07) | | | 32 |
| execute, wall ms | 127 to 155 | 106 to 120 | 80 to 98 |

Not measured at SF100 yet.

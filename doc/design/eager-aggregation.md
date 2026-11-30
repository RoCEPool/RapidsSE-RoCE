# Eager aggregation: GROUP BY before the join of the tables it groups by

## Problem

TPC-H Q10 sums the revenue of `lineitem` (joined to `orders`) by seven columns
of `customer` and `nation`. The plan joined all four tables first. It carried
the customer's strings along with each of about 114 thousand lineitem rows,
then grouped by seven keys, five of them strings. In the join and the group
these strings cost about as much as everything else in the query together.

## Rewrite

`SqlPlanner::plan` (`bEagerAggregation`) rewrites the statement text and plans
the new text. Let **B** be the tables of the GROUP BY columns and **A** the
other tables. A statement of the form

```sql
SELECT <columns of B>, AGG(<expr of A>) ... FROM <A tables>, <B tables>
WHERE <on A> AND <on B> AND <column of A> = <column of B>
GROUP BY <columns of B> [HAVING ...] [ORDER BY ...] [LIMIT n]
```

becomes

```sql
SELECT <columns of B>, AGG'(eagg_t.eagg_aN) ...
FROM <B tables>,
     (SELECT <column of A> AS eagg_k0, AGG(<expr>) AS eagg_aN
      FROM <A tables> WHERE <on A> GROUP BY <column of A>) eagg_t
WHERE <on B> AND <column of B> = eagg_t.eagg_k0
GROUP BY <columns of B> ...
```

Here AGG' is AGG for SUM, MIN and MAX, and SUM for COUNT. Every group of the
statement is a union of groups of the inner query, so the result is the same.

**No outer GROUP BY.** The outer GROUP BY can be dropped (each aggregate is
then the inner value) when two things hold:

- the B column joined to the inner query is unique in its table;
- every other table of B is reached by an equality on a unique column of its
  own (Q10: `customer` by `c_custkey`, `nation` by `n_nationkey`).

Each group of the statement is then a single row of the inner query.

**Uniqueness.** `STORE::bColumnKeysUnique` (in `IndexTree.cpp`) answers true
for an index declared unique. Otherwise it reads the single-column integer
index of the column in every partition, on a grid of one node only. The answer
is kept per table data epoch. Statements are planned again whenever the epoch
moves, so an answer is never used after the data has changed.

## When it is applied

The rewrite is made only where it is safe and pays:

- the statement is a single SELECT: no UNION, no WITH, no hints, no DISTINCT;
- FROM is three or more plain tables joined by commas;
- GROUP BY lists three or more plain columns;
- the aggregates are SUM, COUNT, MIN or MAX, without DISTINCT, over columns of
  A only;
- the columns outside the aggregates belong to B;
- the WHERE has no subquery;
- exactly one equality joins A to B;
- A has a condition of its own (so the inner query has a filter to apply).

Every other conjunct mixing A and B makes the statement ineligible.

Of the 22 TPC-H queries, only Q10 qualifies.

## Results

On local SF1 with four partitions, Q10 executes in about 190 ms before and
90 ms after. Keeping the outer GROUP BY alone gained nothing: the group of 37
thousand rows by seven keys cost as much as the join it replaced.

## Switch and tests

- Job tag `/optimiser_off_eager_agg` plans the statement as written.
- Job tag `/eager_agg_trace` writes the rewritten statement to the log.
- `Regression/eagerAgg.test` checks the rewrite against expected rows from
  SQLite on the same data, with and without the tag. It covers SUM, COUNT(*),
  MIN, MAX, ORDER BY with LIMIT, and keys that have no match. It then loads a
  duplicate key, so that the outer GROUP BY stays.

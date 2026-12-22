# The cost of a join order on more than one node

## Why

One number stood for two things. A join step cost `lookups + rows read`, and a lookup was
counted once, once a node or once a partition of the grid depending on how the rows reach
the joined table: the same number was the work and the sending. TPC-H at SF100 on two
machines of 24 partitions (2026-12-21) showed that it could not be right for two queries at
once:

- Q9: a join by key (orders by o_orderkey) counted 48 times put orders first; the order
  that starts from part is faster (5.70 s against 3.91 s with 8 data connections).
- Q21: the same join counted twice (once a node) moved it before NOT EXISTS (lineitem),
  which is checked in the partition the rows are in: 15 million rows went to orders and
  7 million back, where the order before sent 1.3 million (1.59 s against 1.22 s).

Two other optimisers were looked at for how they separate these. DuckDB's join order
optimiser costs an order by the cardinalities of what the joins produce and puts its effort
into estimating them; it runs on one machine and has nothing to send. StarRocks searches the
join order together with how the rows are distributed (shuffle, broadcast, bucket shuffle,
colocate): moving rows has its own cost, and a join of two tables bucketed on the join key
is made where the rows are. The cost below takes the first for the rows and the second for
what is moved.

## The cost

For every step of an order (`Card_StreamPer::dEstRows`, when the grid has more than one
node; job tag `/optimiser_off_join_cost_move`: the cost of one node, as before):

    step = what is moved + lookups + rows read

in lookups (one lookup in an index, or one row read next to the one before it, is 1).

How the rows reach the joined table (`nJoinFanOut`, `JH_*`):

| | when | moved | lookups | rows read |
|---|---|---|---|---|
| here | lookup by the partition column of the table, from the partition column of the table the rows were last read from | 0 | arriving rows | fan-out each |
| replicated | the table is on every partition | 0 | arriving rows | fan-out each |
| hash | lookup by the partition column | arriving rows x 2 | arriving rows | fan-out each |
| by key | one integer key, each key in one partition (the directory of ptn-directory.md) | arriving rows x 8 | arriving rows | 1 each |
| broadcast | any other column | (in the lookups) | arriving rows x partitions of the grid | the less of: fan-out each x 4 (rows that lie anywhere in the partition), or 0.3 x the rows of the table (it is scanned whole against a hash table of the arriving rows) |

The scan of the first table counts as the rows it keeps plus 0.18 of the rows it reads (a tenth
with the cost of one node; see the measurement below).

Rows after a step:

- a join: arriving rows x fan-out / the fan-outs of the other join predicates x the share
  the table's filters keep. Predicates on one column of the joined table are counted once:
  TPC-H Q5's customer is joined on c_nationkey to supplier and to nation, which say the same
  thing; counted twice, 216 suppliers met 216 customers where they meet 130 thousand.
- EXISTS and NOT EXISTS: half of the arriving rows; they read half of the fan-out (they
  stop at a row that matches). They were counted as a join that multiplies the rows.

Filters (`Card_FiltPredList.cpp`), with this cost: LIKE keeps a tenth (0.3 before; '%green%'
of Q9 keeps 5.4%); a column between two literals keeps the values between them over the
distinct values of the column (a month of l_shipdate: 1.23% estimated, 1.25% true; two
bounds at 0.3 each kept 9%).

Two orders are a tie when their costs are within a hundredth (a tenth with the cost of one
node); the buffers sent between the nodes then decide, as before.

## The weights

Measured at SF100 on the two machines, of threads that also waited, so the times bound the
weights: a row to the partition of its key 1.25 us (Q7, 14.6 million rows to supplier in
0.38 s of 48 threads); a row by key 1.5 us with data connections (Q9), 4.9 us through the
one connection before (Q7); a row read through an index on another column than the
partition column 0.8 us against 0.19 us by the partition column (Q21); a row of a table
scanned whole 0.05 us (Q7, lineitem). The values in the table are those with which the cost
puts the orders of three queries in the order they were measured in:

| Query | orders, fastest first (ms, best of three, SF100) |
|---|---|
| Q7 | nation, customer, orders, lineitem, supplier 1557; the same from customer 1788; supplier, nation, lineitem, orders, customer 3296 |
| Q9 | part, partsupp, supplier, lineitem, orders 6672; from partsupp 7409; from orders 8634 |
| Q21 | NOT EXISTS before the join with orders 1221; after it 1590 |

Job tags `/cost_move = <n>` and `/cost_move_key = <n>` set the two weights of what is moved
for a statement. `/jo_costs` writes every order with its cost and, per step, how the rows
get there, rows in, what is moved, lookups, rows read and rows out; `/jo_pick = <n>` runs
one of them (`aws/probe.py` does both and times the cheapest order of each starting table).

## What it gives on two local nodes

SF1, two partitions a node, best of five, rows of all 22 queries the same as before:
Q7 147 to 104 ms (it starts from nation and customer), Q21 144 to 122 ms (NOT EXISTS before
orders), Q8 71 to 60 ms; the other plans do not change. SF0.1, six partitions a node:
Q21 126 to 104 ms, the others do not change.

## Measured at SF100 (2026-12-21)

Two r6a.12xlarge, 24 partitions a node, one data connection a partition, against main on the
same machines, best of three: the 22 queries 24.9 s to 19.7 s (20.8% less), 1.7 times DuckDB
2.0.1 (2.2 before); the rows of all 22 as DuckDB.

Every starting table forced (`/jo_pick`), ms, the order this cost takes first:

| Query | Taken | The others |
|---|---|---|
| Q7 | 1133 (nation, customer) | customer 1299, supplier 1889, orders 4247, lineitem 4989 |
| Q9 | 3708 (part) | partsupp 4255, supplier 4472, nation 4796, orders 6631, lineitem 16099 |
| Q21 | 1374 (nation, supplier) | supplier 1364, orders 5763, lineitem 8075 |

Q19 was the one query it got wrong: with a tenth for a row of the first scan, lineitem first
looked 13% cheaper than part first and ran in 1138 ms against 751 ms. The scan of lineitem took
20.1 s of handler time for 600 million rows, 0.18 of a lookup a row, and that is the weight
now (`C_SCAN_HEAD`); with it part first is 18% cheaper at 48 partitions, and the orders of Q7,
Q9 and Q21 in the listings of that run stay the same. Q21 with the switch off and on ran the
same stages with the same rows (1170 and 1261 ms are two runs of one plan).

## Not measured yet

Q19 at SF100 with the new weight.

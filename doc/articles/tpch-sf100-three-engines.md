# TPC-H SF100: RapidsSE, DuckDB and StarRocks on the same machines

Measured on 28 December 2026 on AWS, 2× r6a.8xlarge.

## Summary

On the same machines and the same SF100 data, the 22 queries take **9244 ms on RapidsSE (two machines), 10793 ms on StarRocks (two machines) and 13355 ms on DuckDB (one machine)**. RapidsSE is 14% faster than StarRocks and 31% faster than DuckDB. All three return the same rows for all 22 queries, and nothing crashed during the run.

![Total time of the 22 queries on the three engines](tpch-sf100-three-engines/en/f01.svg)

- **Against DuckDB:** faster on 15 of the 22 queries; the total is 0.69 of DuckDB's. DuckDB uses one machine, RapidsSE two.
- **Against StarRocks:** faster on 11 queries and slower on 11; the total is 0.86 of StarRocks'. Both use the same hardware.
- **Fastest of the three:** RapidsSE is ahead of both other engines on 10 queries.

## Setup

| Item | Value |
|---|---|
| Machines | 2 AWS r6a.8xlarge, 32 cores and 256 GB each, us-east-2, one placement group |
| Data | TPC-H SF100, about 107 GB of text, generated once; all three engines read the same files |
| DuckDB | 2.0.1, one machine (one of the two) |
| RapidsSE | `main` with #129 (two copies of `orders`), two machines, 16 partitions each |
| StarRocks | 4.0.8, two machines: one backend on each, the frontend on one of them; tables and buckets as in StarRocks' own TPC-H kit, one replica; full statistics collected before the queries |
| Timing | DuckDB and StarRocks: each query once, then the best of three more runs. RapidsSE: the best time inside the engine |
| Queries | The same 22 SQL texts; two spellings in Q01 and Q22 that StarRocks does not parse are rewritten with the same meaning |
| Cost | About 2 USD; the machines were terminated after 33 minutes |

The run is `tests/tpch_sf1_correctness/aws/run_scale.sh` with `BASE_REF=starrocks`; the StarRocks part is `aws/starrocks_run.sh` and `aws/starrocks.py`.

## Every query

![Time of each of the 22 queries](tpch-sf100-three-engines/en/f02.svg)

Milliseconds. A ratio below 1 means RapidsSE is faster. The fastest engine of each query is in bold.

| Query | DuckDB, 1 machine | RapidsSE, 2 machines | StarRocks, 2 machines | RapidsSE / DuckDB | RapidsSE / StarRocks |
|---|---:|---:|---:|---:|---:|
| Q01 | 1059 | **619** | 1270 | 0.58 | 0.49 |
| Q02 | **115** | 163 | 118 | 1.42 | 1.38 |
| Q03 | 579 | 490 | **315** | 0.85 | 1.56 |
| Q04 | 398 | **192** | 253 | 0.48 | 0.76 |
| Q05 | **458** | 485 | 569 | 1.06 | 0.85 |
| Q06 | 190 | 212 | **49** | 1.12 | 4.33 |
| Q07 | **460** | 662 | 547 | 1.44 | 1.21 |
| Q08 | 402 | **304** | 488 | 0.76 | 0.62 |
| Q09 | 1848 | **1158** | 1620 | 0.63 | 0.71 |
| Q10 | 909 | **534** | 600 | 0.59 | 0.89 |
| Q11 | **66** | 199 | 97 | 3.02 | 2.05 |
| Q12 | 396 | 260 | **131** | 0.66 | 1.98 |
| Q13 | 1267 | **709** | 1012 | 0.56 | 0.70 |
| Q14 | 341 | 329 | **111** | 0.96 | 2.96 |
| Q15 | 294 | 375 | **139** | 1.28 | 2.70 |
| Q16 | 368 | 590 | **198** | 1.60 | 2.98 |
| Q17 | 371 | **155** | 168 | 0.42 | 0.92 |
| Q18 | 1711 | **379** | 1771 | 0.22 | 0.21 |
| Q19 | 466 | 360 | **182** | 0.77 | 1.98 |
| Q20 | 334 | 289 | **167** | 0.87 | 1.73 |
| Q21 | 1037 | **607** | 784 | 0.59 | 0.77 |
| Q22 | 286 | **173** | 206 | 0.60 | 0.84 |
| **Total** | **13355** | **9244** | **10793** | **0.69** | **0.86** |

## Query by query against StarRocks

The hardware is the same and each engine wins 11 queries. The queries RapidsSE wins are mostly the long ones and the ones it loses are mostly short, so the total is still in its favour.

![Ratio of RapidsSE to StarRocks for each query](tpch-sf100-three-engines/en/f03.svg)

## Query by query against DuckDB

DuckDB is a single-machine engine, so this is two machines against one. RapidsSE is faster on 15 queries; of the 7 it loses, Q11, Q02 and Q16 are short queries.

![Ratio of RapidsSE to DuckDB for each query](tpch-sf100-three-engines/en/f04.svg)

## Where RapidsSE is ahead

### Joins that stay inside a partition: Q09, Q04, Q12

With `orders` partitioned by customer key, a join with `lineitem` on the order key has to send the rows of `orders` to the other machine. RapidsSE now keeps a second copy of `orders` partitioned by order key and reads it when a query uses the order key and not the customer key. The join then runs inside each partition.

![Where the rows go with one copy of orders and with two](tpch-sf100-three-engines/en/f05.svg)

This one has a measurement of its own, the same build with the switch off and on: Q09 went from 2084 ms to 1217 ms, Q04 from 291 ms to 182 ms and Q12 from 313 ms to 273 ms. In this comparison Q09 takes 1158 ms on RapidsSE, 1848 ms on DuckDB and 1620 ms on StarRocks.

### Groups that finish inside a partition: Q18

Q18 looks for the orders whose total quantity is above 300. `lineitem` is partitioned by order key, so all rows of an order are in one partition. Each partition can finish its groups alone and send on only the few orders that pass, instead of gathering 600 million rows in one large hash table first.

![Two ways to group the rows of Q18](tpch-sf100-three-engines/en/f06.svg)

Q18 has the largest gap: 379 ms on RapidsSE, 1711 ms on DuckDB, 1771 ms on StarRocks.

### Other queries where it is ahead

- **Q01:** 619 ms, against 1059 ms (DuckDB) and 1270 ms (StarRocks). An aggregate over the whole table; all partitions of both machines scan in parallel.
- **Q13:** 709 ms, against 1267 ms and 1012 ms. The outer join is a hash scan that counts directly.
- **Q17, Q21, Q22:** 155, 607 and 173 ms, the fastest of the three.

## Where RapidsSE is behind

### Large scans with a date range: Q06, Q14, Q15

These three take a range of ship dates from `lineitem` and aggregate. In this run StarRocks' `lineitem` has `l_shipdate` as its sort key, so it can read only the part inside the range. RapidsSE's `lineitem` is partitioned by order key with the dates in no order, so the date of every row is compared.

![How much is read for a filter on a date range](tpch-sf100-three-engines/en/f07.svg)

**This explanation is inferred from the table definitions**; StarRocks was not profiled. The numbers: Q06 takes 49 ms on StarRocks and 212 ms on RapidsSE, Q14 111 and 329 ms, Q15 139 and 375 ms.

### Short queries: Q11, Q02, Q16

DuckDB needs 66 to 368 ms for these. RapidsSE takes 199, 163 and 590 ms, StarRocks 97, 118 and 198 ms. An earlier CPU profile at a small scale showed a fixed start-up cost in every RapidsSE query, which weighs more the shorter the query is. Which step costs the time in these three at SF100 has not been measured separately.

### Other queries behind StarRocks

- **Q12, Q19, Q20:** StarRocks is 1.7 to 2 times faster; all three filter `lineitem`.
- **Q03, Q07:** StarRocks is 1.56 and 1.21 times faster.

## Notes

- DuckDB runs on one machine, RapidsSE and StarRocks on two. The ratio to DuckDB includes the second machine.
- This is one run, not an average of several.
- StarRocks runs with its default configuration, without tuning; RapidsSE was not adjusted for this run either.
- The machines are r6a.8xlarge. On r6a.12xlarge DuckDB on one machine was faster in an earlier run (11768 ms), so the ratios depend on the machine type.

[日本語版](TPC-H-SF100-3エンジン比較.md)

# Why RapidsSE Is Faster Than DuckDB on TPC-H SF100

*What two machines buy, which design choices make the difference, and where DuckDB still leads*

Measurements of 27 December 2026

## Summary

On 27 December 2026 RapidsSE ran the 22 TPC-H queries at scale factor 100 in **10.99 seconds** on two machines. DuckDB, on one machine of the same type, took **11.77 seconds**. RapidsSE was faster on 12 of the 22 queries, and every query returned the same rows as DuckDB.

The comparison is two machines against one, so RapidsSE used twice the hardware. **On a single machine DuckDB is still the faster engine.** This article explains both facts: why RapidsSE wins when it can spread a query over two machines, and what still separates the two engines on equal hardware.

Four things account for the result:

- **It scales out.** A second machine adds real capacity, because little time is lost moving rows between machines.

- **Each query is compiled to machine code.** The per-row work is as fast as DuckDB's vectorised execution.

- **It uses the order in which tables are stored.** Groups and joins on a primary key need no large hash table.

- **Its hash joins adapt to the data.** Filters are pushed to earlier joins, and the join method is chosen by sampling.

## The measurement

| **Item**    | **Value**                                           |
|-------------|-----------------------------------------------------|
| Benchmark   | TPC-H, scale factor 100, all 22 queries             |
| Machines    | AWS r6a.12xlarge: 48 vCPUs (AMD), 384 GB of memory  |
| DuckDB      | One machine, data in memory                         |
| RapidsSE    | Two machines, 24 partitions on each, data in memory |
| Timing      | Best of three runs of each query, in milliseconds   |
| Correctness | All 22 results of RapidsSE equal those of DuckDB    |

DuckDB ran on one of the two machines that RapidsSE used, in the same session, so both engines saw the same hardware and the same data.

## Results by query

A ratio below 1 means that RapidsSE on two machines was faster than DuckDB on one.

| **Query** | **DuckDB, 1 machine (ms)** | **RapidsSE, 2 machines (ms)** | **RapidsSE / DuckDB** |
|-----------|----------------------------|-------------------------------|-----------------------|
| Q01       | 716                        | 429                           | 0.60                  |
| Q02       | 90                         | 240                           | 2.67                  |
| Q03       | 552                        | 487                           | 0.88                  |
| Q04       | 292                        | 260                           | 0.89                  |
| Q05       | 404                        | 521                           | 1.29                  |
| Q06       | 190                        | 192                           | 1.01                  |
| Q07       | 403                        | 663                           | 1.65                  |
| Q08       | 316                        | 357                           | 1.13                  |
| Q09       | 1760                       | 2039                          | 1.16                  |
| Q10       | 716                        | 602                           | 0.84                  |
| Q11       | 70                         | 241                           | 3.44                  |
| Q12       | 340                        | 295                           | 0.87                  |
| Q13       | 1216                       | 628                           | 0.52                  |
| Q14       | 320                        | 298                           | 0.93                  |
| Q15       | 243                        | 333                           | 1.37                  |
| Q16       | 368                        | 626                           | 1.70                  |
| Q17       | 264                        | 159                           | 0.60                  |
| Q18       | 1792                       | 1184                          | 0.66                  |
| Q19       | 334                        | 315                           | 0.94                  |
| Q20       | 280                        | 379                           | 1.35                  |
| Q21       | 858                        | 587                           | 0.68                  |
| Q22       | 244                        | 152                           | 0.62                  |
| **Total** | **11768**                  | **10987**                     | **0.93**              |

The largest wins are Q13 (about half the time), Q01, Q17, Q22, Q18 and Q21. The largest losses are the short queries Q11 and Q02, then Q16, Q07 and Q09.

## Why it is faster

### 1. It scales out, and crossing machines is cheap

DuckDB runs inside one process on one machine. RapidsSE splits every table into partitions by key and spreads them over the machines of a cluster, so a query runs on all of them at once. That only pays if the machines do not spend their time talking to each other. Three choices keep that cost down:

- **Packed row buffers.** Rows sent between machines are packed before they go on the wire. Before this, Q09 moved about 1 GB each way and lost roughly 430 ms to the network alone.

![Figure 1](why-faster-than-duckdb/f01.svg)

*Figure 1. Packing rows keeps the network from holding a join back.*

- **One copy per machine.** Rows that are broadcast to a hash join are stored once on each machine and shared by its partitions, instead of once per partition.

![Figure 2](why-faster-than-duckdb/f02.svg)

*Figure 2. Broadcast rows are stored once on a machine and shared by its partitions.*

- **A cost model that knows about sending.** The optimiser counts the work of a join and the cost of sending its rows separately, so it picks join orders that keep rows on the machine they are already on.

![Figure 3](why-faster-than-duckdb/f03.svg)

*Figure 3. Counting the cost of sending keeps rows on the machine they are on.*

### 2. Each query is compiled to machine code

RapidsSE turns a query into a chain of stages, writes C code for each stage, compiles it and caches the result. The code for a row contains exactly the comparisons, arithmetic and copies that this query needs, with nothing interpreted at run time.

Q01 shows what this is worth. It scans the whole of lineitem and sums decimal columns; 83% of its CPU time is inside the compiled code. On a single 12-thread laptop at scale factor 10, RapidsSE needs 699 ms and DuckDB 690 ms. Compiled row-at-a-time code matches a vectorised engine on equal hardware, and with two machines the same query takes 429 ms against 716 ms.

![Figure 4](why-faster-than-duckdb/f04.svg)

*Figure 4. A vectorised engine runs generic steps over batches; RapidsSE runs one loop compiled for the query.*

### 3. It uses the order in which tables are stored

TPC-H tables arrive sorted by their primary key, and RapidsSE keeps them that way. Several of the largest wins come from this.

- **Groups leave early (Q18).** Q18 groups 600 million lineitem rows by order key. Because the rows of one order lie next to each other, a group is complete as soon as its buffer has been read. It is handed on at once instead of waiting in a table of millions of groups. Q18: 1184 ms against 1792 ms.

![Figure 5](why-faster-than-duckdb/f05.svg)

*Figure 5. In a table stored by key, a group is finished when its buffer has been read.*

- **Joins without a hash table (Q21).** A join into a table stored in key order uses a short list of key ranges, less than a byte per row, in place of a 14 GB hash table over lineitem. Q21: 587 ms against 858 ms.

![Figure 6](why-faster-than-duckdb/f06.svg)

*Figure 6. A short list of key ranges replaces a hash table over the whole table.*

- **Rows that arrive in order are joined in order.** When the rows reaching a join are already sorted by the join key, each one is looked up next to the previous one. No table is built and nothing is scanned.

![Figure 7](why-faster-than-duckdb/f07.svg)

*Figure 7. Lookups in key order stay next to each other in memory.*

### 4. Hash joins that adapt to the data

- **Filters pushed to earlier joins.** When a later join will discard most rows, a Bloom filter of its keys is applied at an earlier join. In Q09, 95% of the rows produced by one join were dropped by the next; the filter removes them before they are produced.

![Figure 8](why-faster-than-duckdb/f08.svg)

*Figure 8. A Bloom filter of a later join removes rows before an earlier join makes them.*

- **Scan or look up, decided by a sample.** A join can either look each stored row up in the other table or scan the other table once. RapidsSE samples 2048 keys to see how many rows will match and picks the cheaper way.

![Figure 9](why-faster-than-duckdb/f09.svg)

*Figure 9. A sample of 2048 keys decides between looking rows up and scanning once.*

- **Outer joins that only count (Q13).** Q13 joins customers to orders with a left outer join and counts the orders of each customer. RapidsSE keeps the count in the stored customer row, so the joined rows are never produced. Q13: 628 ms against 1216 ms.

![Figure 10](why-faster-than-duckdb/f10.svg)

*Figure 10. The count is kept in the stored row, so joined rows are never produced.*

### 5. It does less work, on every core

- **Top-N keeps N rows (Q10).** A sort followed by a limit keeps only the best N keys and fetches the remaining columns for those rows alone. Q10: 602 ms against 716 ms.

![Figure 11](why-faster-than-duckdb/f11.svg)

*Figure 11. Only the best N keys are kept, and other columns are fetched for those rows alone.*

- **Idle threads help.** The number of partitions is fixed when data is loaded, so a stage could never use more threads than partitions. Threads that have nothing to do now take over part of a busy partition's work.

![Figure 12](why-faster-than-duckdb/f12.svg)

*Figure 12. Threads without a partition of their own share the work of busy partitions.*

- **A column cache for scans.** Scans read decoded columns from memory and test their filter conditions a whole buffer at a time.

![Figure 13](why-faster-than-duckdb/f13.svg)

*Figure 13. Scans read only the columns they need from decoded arrays in memory.*

## Where DuckDB is still faster

The result above should not be read as a claim that RapidsSE is the faster engine on any hardware. Three limits apply.

| **Same hardware, 22 queries**                      | **DuckDB** | **RapidsSE** | **Ratio** |
|----------------------------------------------------|------------|--------------|-----------|
| One AWS machine, SF100 (before the latest changes) | 11.58 s    | 21.80 s      | 1.88      |
| One 12-thread laptop, SF10 (with them)             | 5.53 s     | 7.07 s       | 1.28      |

- **On one machine DuckDB leads.** The single-machine figure at SF100 was measured before the key-order and join changes described above, and has not been repeated since. The laptop figure includes them. Either way, DuckDB needs less CPU time for the same work.

- **Short queries.** Q11 and Q02 take 70 ms and 90 ms in DuckDB and about 240 ms in RapidsSE. Starting a query on a cluster has a fixed cost that a short query cannot hide.

- **Some join-heavy queries.** Q07, Q09 and Q16 are each about 0.26 to 0.28 seconds behind, even with two machines.

A profile of all 22 queries found no single cost that would make every query much faster if removed. About half of the execution time is the compiled per-row code, which is already competitive; the rest is spread over hash and index lookups (14%), thread scheduling (9%), writing rows (9%) and smaller items. The remaining gap has to be closed query by query.

## How the result was reached

| **Date**         | **Two machines, SF100** | **Against DuckDB on one** |
|------------------|-------------------------|---------------------------|
| 25 December 2026 | 12.43 s                 | 1.08 times slower         |
| 27 December 2026 | 10.99 s                 | 0.93 (7% faster)          |

The step between the two runs has two halves. Join filters, the top-N sort and packed row buffers brought the total from 12.43 s to 11.68 s, level with DuckDB. The key-order techniques and the adaptive hash joins (points 3 and 4 above) brought it from 11.68 s to 10.99 s; the run of 27 December measured both figures on the same build by switching those techniques off and on.

One further set of changes was merged after that run and is not in the numbers above. It makes early groups work with any number of partitions (the reason Q18 gained little on two machines of 24 partitions each) and adds the ordered lookups for Q09. On a laptop it cut Q18 by 23% with 24 partitions and Q09 by 13% on two nodes. It has not been measured at SF100.

## Conclusion

RapidsSE is faster than DuckDB on TPC-H SF100 when it runs on two machines, because it turns the second machine into real capacity and because compiled queries, key-ordered storage and adaptive joins keep the work per row low. DuckDB remains ahead on a single machine. The useful reading of the result is that RapidsSE can go on adding machines to a workload, which a single-process engine cannot, while the gap on equal hardware has narrowed from several times to a fraction.


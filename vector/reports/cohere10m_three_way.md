# Cohere 10M vector search: RapidsSE vs pgvector vs Milvus on one machine

Date: 2026-12-31. Branch: `vector-search-1229`.

## Result

On one laptop, with the same benchmark client and the same graph parameters, RapidsSE answers
9 to 26 times more queries per second than pgvector at the same recall on 10 million vectors,
and loads the data 6.5 times faster. Milvus could not hold 10 million vectors on this machine:
its load was stopped after 69 minutes with more than 138 GB on disk and 42 GiB of memory in use.

| | RapidsSE | pgvector | Milvus |
|---|---|---|---|
| Queries per second at recall about 0.966, 32 clients | 1268 | 48 to 142 | no query was run |
| Queries per second, filter 1% | 1747 | 142 | - |
| Queries per second, filter 99% | 793 | 45 | - |
| p99 latency, one client | 10 ms | 53 to 252 ms | - |
| Load and index build | 58 min | 6.3 h | not finished after 69 min |
| Footprint | 37.7 GiB of memory | 93 GB on disk | more than 138 GB on disk, 42 GiB of memory |

## Setup

- Machine: ThinkPad, Intel i7-10750H (6 cores, 12 threads), 64 GB of memory, WSL2 limited to 48 GB,
  one NVMe disk. Only one engine ran at a time; the data of each engine was removed before the next one started.
- Data: Cohere 10M, 768 dimensions, cosine (the `Performance768D10M` cases of VectorDBBench, with the
  1% and 99% filter variants). Top 100 neighbours.
- Client: VectorDBBench 2.0.0 for all three engines. 1, 12 and 32 concurrent clients, 30 seconds each;
  recall and single-client latency over the 1000 test queries.
- Index: HNSW with 16 links per row and construction width 200 in all three engines.
- RapidsSE: `sevecd --sq8 1 --hnsw 16`, everything in memory (no `--lowmem`, no `--ivf`); the graph is
  walked on 8-bit codes and the candidates are re-scored with the float vectors.
- pgvector 1.0.0 on PostgreSQL 17: `shared_buffers` 6 GB, `maintenance_work_mem` 34 GB, 11 parallel build workers.
- Milvus 3.0.8, standalone container, default configuration.

## RapidsSE

| Case | Search width | Recall | Queries per second (1 / 12 / 32 clients) | p99, one client |
|---|---|---|---|---|
| No filter | 200 | 0.909 | 754 / 2546 / 3121 | 1.6 ms |
| No filter | 400 | 0.951 | 449 / 1432 / 1793 | 2.9 ms |
| No filter | 600 | 0.966 | 327 / 937 / 1268 | 10 ms |
| Filter 1% | 400 | 0.952 | 449 / 1417 / 1747 | 2.7 ms |
| Filter 99% | 400 | 1.000 | 279 / 651 / 793 | 8.4 ms |

Load 3510 s (insert 633 s, graph build 2877 s). Peak memory 37.7 GiB.

## pgvector

| Case | Search width | Recall | Queries per second (1 / 12 / 32 clients) | p99, one client |
|---|---|---|---|---|
| No filter | 200 | 0.937 | 60 / 237 / 385 | 34 ms |
| No filter | 400 | 0.967 | 4 / 32 / 48 | 252 ms |
| No filter | 800 | 0.983 | 6 / 40 / 52 | 188 ms |
| Filter 1% | 400 | 0.966 | 30 / 65 / 142 | 53 ms |
| Filter 99% | 400 | 1.000 | 11 / 46 / 45 | 115 ms |

Load 22849 s (insert 1685 s, index build 21164 s). 93 GB on disk.

The table and index are larger than the 48 GB of memory, so queries read from disk and the numbers
depend on what is cached: the width-400 run without a filter came first, right after the build, and
gave 48 queries per second; the same width with the 1% filter, run later, gave 142.

## Milvus

The load of 10 million rows ran for 69 minutes without finishing. The data directory grew past
138 GB and was still growing, and the container used 42 GiB of the 47 GiB available. The run was
stopped when the disk had less than 10 GB left. No query was run. On this machine the only
Milvus numbers are those at 1 million rows below.

## Reference: 1 million rows, same machine and client (2026-12-29 and 12-30)

| | RapidsSE | pgvector | Milvus |
|---|---|---|---|
| Queries per second at recall about 0.96, 32 clients | 3034 (0.963) | 934 (0.958) | 890 (0.965) |
| Load and index build | 259 s | 1044 s | 2735 s |
| Memory | 3.96 GB | about 8.2 GB | 13.15 GB |

## How to read these numbers

- The comparison is at equal recall, not at equal search width: at the same width pgvector reaches a
  higher recall than RapidsSE (0.937 against 0.909 at width 200).
- Each point is one run of 30 seconds per concurrency level; differences of a few percent are noise.
- pgvector and Milvus are limited here by the machine (48 GB of memory, one laptop disk), not by
  their design. On a server with enough memory for their indexes their numbers would be higher.
- RapidsSE keeps everything in memory. Its low-memory mode holds the same data in 9.7 GiB and reaches
  recall 0.949 at 1092 queries per second (measured on 2026-12-30 with the project's own load generator).

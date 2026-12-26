# Row buffers packed between nodes

## What was measured

TPC-H Q09 at SF100 on two r6a.12xlarge (2026-12-25, 2190 ms, DuckDB 1707): the
join with lineitem ended 975 ms into the query, and the last of its 32.6
million rows reached the join with orders at 1442 ms. Half of the rows cross
between the machines (node-data-connections.md). One took about 120 bytes for
six values: 1 GB each way, 430 ms of an 18.75 Gbit network.

Bytes between two local nodes at SF1, times 100, half of it each way, over
2.34 GB/s: Q09 430 ms, Q16 231, Q05 226, Q15 170, Q07 141, Q10 135, Q03 115,
and 2.0 s for the 22 queries, which took 12.4 s.

## What a row buffer holds

A buffer (`Pds`) goes as its members, the strings at its front and the blocks
of the rows at its back. A block of six columns is 80 bytes: 14 of skip list
links, 2 of padding, 8 of a running number, 8 of a header that is the same in
every row, then 8 a value.

## Packing (`src/base/WirePack.cpp`)

- **Links.** Rows are appended at falling addresses, so the next block on a
  level is the last one that a walk up the addresses met on it. The height of
  a block (4 bits) stands for its links. A buffer whose links are not like that
  (a row was taken out again) keeps them as words. The levels a block is not on
  and the padding are never read; they do not come back as they were.
- **Words.** By column, in groups of 64 rows: as they are or as differences to
  the row before, in the bytes of the longest; once for the group when all
  differences are the same (numbers, headers, constants); or the number of an
  earlier column with the same words.
- **Strings.** Copies of what came before within 64 KB, found by a hash of
  four bytes.
- The two roots of the lists and the footer go as they are.

The receiver knows the lengths from the members of the buffer, which go first
and unpacked, then a word: the bytes that follow packed, or 0 when they follow
as they are (fewer than 2048 bytes, not smaller when packed, other buffers
than of rows). The two nodes must run the same version. Nothing read from the
wire is trusted: lengths are checked, and a buffer that does not unpack closes
the connection as a short read does.

Job tag `/optimiser_off_wire_pack`, environment `SE_WIRE_PACK=0`: as they are.

## Measured

Buffers of eight queries at SF1, one core: 6.1 times smaller (Q09 4.9, Q13
17.7), packed at 1.4 to 2.2 GB/s, unpacked at 2.4 to 6.3 GB/s.

All that goes between two local nodes, MB at SF1:

| | Q03 | Q05 | Q07 | Q09 | Q10 | Q13 | Q15 | Q16 | 22 queries |
|---|---|---|---|---|---|---|---|---|---|
| before | 5.4 | 10.6 | 6.6 | 20.1 | 6.3 | 4.1 | 7.9 | 10.8 | 94 |
| packed | 1.4 | 2.2 | 1.9 | 4.9 | 2.3 | 0.7 | 2.3 | 2.8 | 32 |

Two local nodes on 2 cores. On the loopback, which is faster than any network,
the 22 queries took the same (1745 and 1755 ms). With each node held to 100
MB/s, about what a core of the r6a has of its network: Q15 -37%, Q03 -27%, Q05
-26%, Q09 and Q07 -18%, 13 queries together -12.8%.

Not measured on two machines yet.

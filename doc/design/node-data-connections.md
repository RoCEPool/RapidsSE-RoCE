# Data connections between nodes

## What was measured

TPC-H SF100 on two machines (r6a.12xlarge, 48 vCPU, 24 partitions each, 18.75 Gbit between
them), 2026-12-21, Q9 with the join order that starts from part:

- the join with lineitem ended 2.2 s into the query; its 32.6 million rows then took until
  5.4 s to arrive at the join with orders, whose handlers used 2.7 cores in that time;
- in those three seconds 24 threads on each machine (one per partition) were busy more than
  90% of the time (processor time of every thread sampled every 200 ms);
- about 3.4 GB crossed between the machines (34.3 MB at SF1, measured on the loopback), that
  is about 0.55 GB/s each way.

Everything a node sent to another node went through one socket (`Node::pSendSocket`), under
one lock that is taken by spinning (`Parcel::vSendParcelViaSocket`), and was received and
handed on by one receiver thread on the other side (`OP_recvSE.sen`). The bytes that cross
between two local nodes at SF1, times 100, divided by 1.1 GB/s, come close to the whole time
of the queries that send most at SF100 (Q05 0.96 s against 0.95 s measured, Q07 1.36 against
1.23, Q15 0.74 against 0.80, Q16 0.83 against 0.97, Q21 1.57 against 1.32), and the queries
that send next to nothing (Q01, Q13, Q18) take as long as DuckDB.

## Data connections

A node now opens `SE_DATA_SOCKETS` (environment; default one a partition of a node, at most
32; 0: none) more connections to
every other node, after the first one (`connectSE_attemptConnectData` in `OP_connectSE.sen`,
bookkeeping in `src/store/Node.cpp`, namespace `DATACONN`). The other node answers them as it
answers the first: the answer demon reads the name of the node and starts a receiver demon,
which claims the new socket (`node.recvSocketClaim`). So every data connection has its own
receiver thread.

What goes where (`Parcel::vSendParcelViaSocket`):

- what a stage of partition streams sends (buffers and markers) goes through the data
  connection numbered by the sending partition, modulo the number of connections;
- everything else (jobs, acknowledgements, what a stage on the origin or on the nodes sends)
  stays on the first connection.

Order: the receiving stage needs what one partition sent in the order it was sent (its rows,
then its marker). One partition always uses the same connection, so that holds. A stage decides
once, at its first send, whether it uses the data connections (all of them are open to every
other node) or the first connection, and keeps to that (`Stage::m_iDataConns`): a query that
runs while the connections are still being opened does not change over half way.

When a node goes, its data connections are closed with its first connection
(`DATACONN::vClose`); they are opened again after the first connection is.

Job tag `/stageTimes` writes one line a stage and node to the log:
`stageSend stage <n> to node <id> through the data connections | the first connection`.

## A broadcast by key sends a node only what it can need

A broadcast to a stage that starts with a join by one integer key hands each row to the
partition that holds the key (doc/design/ptn-directory.md). The sending node still sent every
row to every other node, where the rows without a match were dropped. When the key is in one
row of the whole grid, a row whose key is on the sending node has no match anywhere else:
`aExtern_BroadcastKeyedRemote` (IndexTree.cpp) makes the buffer that is sent from the rows
whose key is not in the directory of the sending node.

That one row of the grid has the key is not known from the data of one node. It is taken from
the index: `CREATE UNIQUE INDEX`. The engine enforces a unique index only on the partition
columns of its table, and refused one on other columns; a table partitioned on the key is
reached by a hash cast, so no broadcast by key ever met a unique index. A unique index on
other columns is now kept as an index that is **declared unique and not enforced**
(`IndexDef::m_bDeclaredUnique`, set in `index.isValidUniqueIndex`): the engine does not check
it and takes the word of the statement. If the data has a key in two rows on two nodes, a
join through that index can miss rows. Nothing else uses the declaration (no estimate, no
plan choice). From SQL the word UNIQUE was lost before the index was made (it was put on the
tags of the session after those of the statement had been copied, and stayed for every later
statement): it is now on the tags of its statement.

The TPC-H schema of the tests declares `IxO_ORDERKEY` on orders unique (o_orderkey is the
primary key of orders in the TPC-H specification). Two nodes, SF1, bytes between the nodes:
Q9 34.3 MB before, 20.2 MB now; Q7 15.0 and 8.1; Q21 17.3 and 10.7; the rows are the same.
Job tag `/optimiser_off_broadcast_keyed_local`: every row is sent. Job tag
`/broadcast_keyed_unique`: the statement says so for an index that is not declared unique.

## Measured on two machines

TPC-H SF100, 2 x r6a.12xlarge, 24 partitions each, 2026-12-21, best of three, rows as DuckDB's.
Q9 with the join order that starts from part and the broadcast by key that sends a node only
what it can need:

| Data connections | Q9, ms | Q7, ms | Q21, ms | Q9: MB/s a machine sends, average while sending / fastest 200 ms |
|---:|---:|---:|---:|---|
| 0 (the first connection only) | 5629 | 1275 | 2848 | 265 / 470 |
| 8 | 3789 | 1155 | 1544 | 688 / 1020 |
| 16 | 3216 | 977 | 1793 | 690 / 1780 |

With 8 connections the call stacks at 60% of Q9 showed, on each machine, 13 to 18 threads
waiting for the lock of a socket (`Lock::vGrabWrite` in `Parcel::vSendParcelViaSocket`) and 4 in
`sendto`: three partitions shared a connection. The default is therefore one connection a
partition of a node; that number (24 here) has not been measured.

Q21 in this table runs the join order that the switch join_probe_keyed gives it, which is
slower than the order without the switch (1221 ms with 8 connections): with the join by key
counted once a node the order joins orders before NOT EXISTS (lineitem), which is checked in
the partition the rows are in, and sends 15 million rows to orders and 7 million back where
the other order sends 1.3 million. Open.

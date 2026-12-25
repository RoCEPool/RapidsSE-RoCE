# RapidsSE-RoCE JDBC Driver 2.0.1

A type 4 JDBC driver for RapidsSE (RapidsSE-RoCE), written from the specifications in the
RapidsSE-RoCE repository:

- `doc/source/interfaces/wireline/v5` (wireline protocol version 5: message header, dialogs)
- `src/wlp/thrift/messageDefinitions` (the Thrift message definitions)
- `doc/source/interfaces/jdbcDriver` (connection URL, properties, supported JDBC features)

It has no dependencies: the Thrift Compact Protocol encoding the server uses is implemented in
the driver (`wire/CompactReader`, `wire/CompactWriter`), so the jar is about 100 KB and needs
neither libthrift nor SLF4J. It is compiled for Java 11.

## Use

```java
// the driver registers itself; Class.forName("io.rocepool.rapidsse.jdbc.Driver") also works
try (Connection c = DriverManager.getConnection("jdbc:se://node1:9123,node2:9123?logintimeout=5");
     PreparedStatement p = c.prepareStatement("select agent_id, count(*) from agent_events where ts >= ? group by agent_id")) {
    p.setTimestamp(1, Timestamp.valueOf("2026-12-22 00:00:00"));
    try (ResultSet r = p.executeQuery()) {
        while (r.next()) System.out.println(r.getString(1) + " " + r.getLong(2));
    }
}
```

| | |
|---|---|
| Driver class | `io.rocepool.rapidsse.jdbc.Driver` |
| URL | `jdbc:se://host[:port][,host[:port]...][?key=value[&key=value...]]` |
| Default host and port | `localhost:9123` |

With several hosts the driver starts at a random one and tries the others when a node does not
answer. IPv6 addresses go in square brackets. Property keys and values may be quoted with `'`
or `"`. Properties can also be passed in the `java.util.Properties` argument; the URL wins.

### Properties

| Key | Default | Meaning |
|---|---|---|
| `tcpnodelay` | `true` | Disable the Nagle algorithm on the connection |
| `logintimeout` | `0` | Seconds to wait for the TCP connection and the login; 0 waits without limit |
| `continuebatchonerror` | `false` | Keep executing the remaining statements of a batched query after one fails |
| `maxrowstoreturn` | `-1` | Upper limit of rows returned per statement; -1 returns all |
| `rowsperrowdataresponse` | `10000` | Maximum rows the server puts in one `RowDataResponse` message |
| `insertspooldir` | (none) | Extension: directory shared with the node; enables `INSERT ... VALUES` (below) |
| `insertspoolserverdir` | = `insertspooldir` | Extension: the node's path of that directory, when it differs |
| `unsafestringliterals` | `false` | Extension: send string parameters containing `'` or `\` as literals anyway (below) |

## What it implements

- **Connection Dialog**: welcome message, protocol compatibility (a server of another protocol
  version is reported with the versions it accepts), clear-text tunnel, authentication, session.
- **Query Dialog**, single and batched: several statements in one string, their result sets and
  update counts through `getMoreResults()`, errors per statement, `continuebatchonerror`.
- **Ping Dialog** for `Connection.isValid()`, and a `DisconnectRequest` on `close()`.
- **Result sets** are read-only and forward-only, and streamed: one `RowDataResponse` at a time,
  so a large result is never held in memory as a whole. When a second statement runs on a
  connection whose first statement still has rows to read, those rows are read into memory first
  (the protocol runs one dialog per connection at a time), so nothing is lost.
- **Prepared statements**. RapidsSE answers the prepared-statement messages of the protocol with
  "not supported", so parameters are written into the statement text as SQL literals by the driver.
- **Batches**: `Statement.addBatch/executeBatch` and `PreparedStatement.addBatch/executeBatch`
  are sent as one batched query, with `BatchUpdateException` and per-statement update counts.
- **DatabaseMetaData** from the system tables: `getTables`, `getColumns`, `getIndexInfo`,
  `getSchemas`, `getCatalogs`, `getTableTypes`, `getTypeInfo`. Calls RapidsSE has no information
  for return empty result sets with the standard columns.
- **Timeouts**: `logintimeout`, `Connection.setNetworkTimeout()` and `Statement.setQueryTimeout()`.
  Protocol 5 cannot cancel a statement, so a statement that passes its timeout fails with
  `SQLTimeoutException` and the connection is closed.
- **Types**: BOOLEAN, INTEGER (64 bit), DECIMAL, FLOAT (double precision), DATE, TIME, TIMESTAMP
  (microseconds), VARCHAR/CHAR, intervals as text; the conversions of the JDBC specification
  table, plus `getObject(i, LocalDate/LocalDateTime/LocalTime.class)`.

### INSERT (extension)

RapidsSE has no INSERT, UPDATE or DELETE statement. Rows are added with `LOAD`, which reads a
delimited file on the node. When `insertspooldir` names a directory that the client and the node
both see, the driver runs

```sql
INSERT INTO table [(columns)] VALUES (literals or ?)[, (...)]
```

by writing the rows to a file there, issuing `LOAD` for it and deleting the file. A
`PreparedStatement` batch becomes one file and one `LOAD`. Without the property an INSERT fails
with a message that names it. `INSERT ... SELECT` and expressions in `VALUES` are not run.

Limits of this route, all from `LOAD`: an empty string is stored as NULL; with a list of hosts
the directory must be visible to every node in the list; for a `replicated` table use
`loadReplicated` yourself.

#### Values RapidsSE cannot store (checked since 2.0.1)

`LOAD` gives no error for a value it cannot read: it leaves the whole row out, or stores a
different value. Measured on RapidsSE 1.2.0-dev2, and now checked by the driver before the file
is loaded, so that the INSERT fails with `row N, column NAME (TYPE): reason` and nothing of the
batch is loaded:

| Column type | What the engine stores | Anything else |
|---|---|---|
| INTEGER | -9223372036854775806 to 9223372036854775806 | row dropped |
| DECIMAL(p,s) | at most 16 digits in all, whatever `p` declares (19 is the largest it accepts) | digits lost |
| FLOAT | finite values, magnitude from 2.2250738585072014E-308 | NaN and infinity: row dropped; smaller magnitudes: NULL |
| DATE, TIMESTAMP | years 1900 to 2155; microseconds | a year below 100 is stored as 20xx; other years: row dropped |
| VARCHAR(n), CHAR(n) | `n` counts UTF-8 bytes, and one value holds at most 4000 bytes even when `n` is larger (`C_VCH_SIZE_MAX`) | over `n`: cut, possibly inside a character; over 4000: row dropped |
| NOT NULL column | | NULL or an empty string: row dropped |

The text `null` (in any letter case) is loaded as text, not as NULL (2.0.0 stored it as NULL).
After every LOAD the driver compares the number of rows the node reports with the number it
sent and fails the statement when they differ; in that case the rows that did load stay in the
table, because RapidsSE has no DELETE.

In Kubernetes the spool directory is a volume mounted in both the client pod and the RapidsSE
pod (`insertspooldir` = the client's mount path, `insertspoolserverdir` = the node's).

### Not supported

Transactions (auto-commit only: `setAutoCommit(false)` is accepted with a warning, `rollback()`
after a statement ran fails), callable statements, savepoints, updatable or scrollable result
sets (`TYPE_SCROLL_INSENSITIVE` is accepted as a request, for JMeter, and still moves forward
only), `Statement.cancel()`, generated keys, binary parameters, arrays, LOBs, SQLXML.

## Behaviour of RapidsSE 1.2.0-dev2 the driver works around

Found while testing against a node built from `main` (2496580):

1. **A string literal with a doubled single quote (`'it''s'`) in a WHERE clause ends the server
   process** (assertion in `Card_Predicate.cpp:173`); in a select list it is an internal error.
   **Backslashes in a string literal are dropped** from the value. The driver therefore refuses a
   string *parameter* that contains `'` or `\` with an `SQLException` instead of sending it
   (`unsafestringliterals=true` turns the check off). Statement text you write yourself is sent
   as it is. Rows inserted through the spool directory may contain any character.
2. **A decimal literal such as `0.0` compared with a FLOAT column fails** ("decimal value exceeds
   float value limits"). `setDouble/setFloat` parameters are written as float literals (`0.0e0`).
3. **A system table queried without WHERE returns its first columns whatever the select list
   names**, and returns every row once per partition. The driver reads system tables with
   `SELECT *`, finds the columns by name and removes the duplicates.
4. **A statement sent before the node has finished starting may never return.** Use `logintimeout`
   and `setQueryTimeout` if the client may start before the node is ready.
5. Every new statement text costs about 150-200 ms the first time (the engine compiles it) and
   about 45 ms after that, on the 2-core test machine. A parameter value is part of the text, so
   a prepared statement run with a new value is a new text.

## Differences from `shell/sejdbc-1.1.0.jar`

- `prepareStatement(sql)` works with the JDBC default result set type (1.1.0 rejects a prepared
  statement that is not `TYPE_SCROLL_INSENSITIVE`).
- No libthrift and no SLF4J in the jar; no SLF4J warning at start.
- Host failover, `setQueryTimeout`, `setNetworkTimeout`, `closeOnCompletion`,
  `getParameterMetaData`, `getIndexInfo`, SQLSTATE values derived from the server's error class.
- INSERT through a spool directory.
- The package is `io.rocepool.rapidsse.jdbc`, so both drivers can be on one class path. Both
  accept `jdbc:se:`; name the driver class explicitly if both are present.

## Build and test

```
./build.sh          # JDK 11 or later, nothing else: build/rapidsse-jdbc-2.0.1.jar
./build.sh test     # 32 tests against a running node (SE_HOST, SE_PORT; default 127.0.0.1:9123)
```

The tests create and drop tables named `jt_*` and write load files to a temporary directory on
the machine they run on, so they need a node on the same machine.

`tools/GenStubs.java` generates the `Base*.java` classes (every JDBC interface method as "not
supported"); the driver classes override what RapidsSE supports.

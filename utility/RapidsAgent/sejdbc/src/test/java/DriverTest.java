import java.io.OutputStream;
import java.math.BigDecimal;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.file.Files;
import java.nio.file.Path;
import java.sql.*;
import java.time.LocalDate;
import java.time.LocalDateTime;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Properties;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Tests of the driver against a running RapidsSE node: java DriverTest [host [port]].
 * No test framework: each test is a method that throws when something is wrong.
 */
public class DriverTest {
    static String host = "127.0.0.1";
    static int port = 9123;
    static String url;
    static Path spool;
    static int passed, failed;
    static final List<String> failures = new ArrayList<>();

    interface Test { void run() throws Exception; }

    static void test(String name, Test t) {
        long t0 = System.nanoTime();
        try {
            t.run();
            passed++;
            System.out.printf("ok    %-58s %5d ms%n", name, (System.nanoTime() - t0) / 1_000_000);
        } catch (Throwable e) {
            failed++;
            failures.add(name);
            System.out.printf("FAIL  %s%n      %s%n", name, e);
            StackTraceElement[] st = e.getStackTrace();
            for (int i = 0; i < Math.min(4, st.length); i++) System.out.println("        at " + st[i]);
        }
    }

    static void eq(Object want, Object got) {
        if (want == null ? got != null : !want.equals(got))
            throw new AssertionError("expected <" + want + "> (" + (want == null ? "" : want.getClass().getSimpleName()) + ") but got <" + got + "> (" + (got == null ? "" : got.getClass().getSimpleName()) + ")");
    }

    static void yes(boolean c, String what) {
        if (!c) throw new AssertionError(what);
    }

    static <T extends Throwable> T fails(Class<T> type, Test t) throws Exception {
        try {
            t.run();
        } catch (Throwable e) {
            if (type.isInstance(e)) return type.cast(e);
            throw new AssertionError("expected " + type.getSimpleName() + " but got " + e, e);
        }
        throw new AssertionError("expected " + type.getSimpleName() + " but nothing was thrown");
    }

    static Connection open(String props) throws SQLException {
        return DriverManager.getConnection(url + (props.isEmpty() ? "" : "?" + props));
    }

    static void drop(Statement s, String table) {
        try { s.execute("drop table " + table); } catch (SQLException ignored) { }
    }

    static long count(Statement s, String table) throws SQLException {
        try (ResultSet r = s.executeQuery("select count(*) from " + table)) { r.next(); return r.getLong(1); }
    }

    public static void main(String[] a) throws Exception {
        if (a.length > 0) host = a[0];
        if (a.length > 1) port = Integer.parseInt(a[1]);
        url = "jdbc:se://" + host + ":" + port;
        spool = Files.createTempDirectory("sejdbc-spool");
        System.out.println("RapidsSE JDBC driver tests against " + url + ", spool " + spool);

        // ------------------------------------------------------------------ URL and properties
        test("URL: this driver's and other drivers' URLs", () -> {
            Driver d = DriverManager.getDriver("jdbc:se://x");
            eq("io.rocepool.rapidsse.jdbc.Driver", d.getClass().getName());
            yes(d.acceptsURL("jdbc:se:"), "jdbc:se: accepted");
            yes(!d.acceptsURL("jdbc:other://localhost"), "another driver's URL is not this driver's");
            eq(null, d.connect("jdbc:other://localhost", new Properties()));
            eq(2, d.getMajorVersion());
        });
        test("URL: bad port, bad property value, unterminated quote", () -> {
            fails(SQLException.class, () -> DriverManager.getConnection("jdbc:se://localhost:99999"));
            fails(SQLException.class, () -> DriverManager.getConnection("jdbc:se://localhost:x"));
            fails(SQLException.class, () -> DriverManager.getConnection(url + "?tcpnodelay=maybe"));
            fails(SQLException.class, () -> DriverManager.getConnection(url + "?rowsperrowdataresponse=0"));
            fails(SQLException.class, () -> DriverManager.getConnection(url + "?a='b"));
        });
        test("URL: property info lists the specified properties", () -> {
            DriverPropertyInfo[] p = DriverManager.getDriver(url).getPropertyInfo(url + "?maxrowstoreturn=7", null);
            List<String> names = new ArrayList<>();
            for (DriverPropertyInfo i : p) { names.add(i.name); if (i.name.equals("maxrowstoreturn")) eq("7", i.value); }
            yes(names.containsAll(Arrays.asList("tcpnodelay", "logintimeout", "continuebatchonerror", "maxrowstoreturn", "rowsperrowdataresponse")), names.toString());
        });

        // --------------------------------------------------------------------------- connecting
        test("connect: several hosts, a dead one is skipped; quoted properties", () -> {
            for (int i = 0; i < 4; i++)
                try (Connection c = DriverManager.getConnection("jdbc:se://127.0.0.1:1," + host + ":" + port + "?\"tcpnodelay\"='true'&logintimeout=5")) {
                    yes(c.isValid(5), "valid");
                }
        });
        test("connect: nothing listening gives a clear error", () -> {
            SQLException e = fails(SQLException.class, () -> DriverManager.getConnection("jdbc:se://127.0.0.1:1?logintimeout=2"));
            yes(e.getMessage().contains("127.0.0.1:1"), e.getMessage());
            eq("08001", e.getSQLState());
        });
        test("connect: a port that is not RapidsSE is recognised", () -> {
            try (ServerSocket ss = new ServerSocket(0)) {
                Thread t = new Thread(() -> { try (Socket s = ss.accept()) { s.getOutputStream().write("HTTP/1.1 400 Bad\r\n".getBytes()); s.getOutputStream().flush(); Thread.sleep(300); } catch (Exception ignored) { } });
                t.start();
                SQLException e = fails(SQLException.class, () -> DriverManager.getConnection("jdbc:se://127.0.0.1:" + ss.getLocalPort() + "?logintimeout=3"));
                yes(e.getMessage().contains("not a RapidsSE client port"), e.getMessage());
            }
        });
        test("connect: logintimeout ends a login the server never answers", () -> {
            try (ServerSocket ss = new ServerSocket(0)) {
                Thread t = new Thread(() -> { try (Socket s = ss.accept()) { s.getOutputStream().write("RapidsSE".getBytes()); s.getOutputStream().flush(); Thread.sleep(6000); } catch (Exception ignored) { } });
                t.setDaemon(true);
                t.start();
                long t0 = System.currentTimeMillis();
                SQLException e = fails(SQLException.class, () -> DriverManager.getConnection("jdbc:se://127.0.0.1:" + ss.getLocalPort() + "?logintimeout=1"));
                long ms = System.currentTimeMillis() - t0;
                yes(ms >= 900 && ms < 4000, "took " + ms + " ms: " + e.getMessage());
            }
        });
        test("connect: a server of another protocol version is reported", () -> {
            try (ServerSocket ss = new ServerSocket(0)) {
                Thread t = new Thread(() -> {
                    try (Socket s = ss.accept()) {
                        OutputStream o = s.getOutputStream();
                        o.write("RapidsSE".getBytes());
                        o.flush();
                        s.getInputStream().read(new byte[64]);
                        io.rocepool.rapidsse.jdbc.wire.CompactWriter w = new io.rocepool.rapidsse.jdbc.wire.CompactWriter(8);
                        w.i32(1, 5); w.i32(2, 6); w.i32(3, 7); w.string(4, "9.9"); w.string(5, "build"); w.string(6, "protocol version not supported");
                        byte[] b = w.finish(); int n = w.length();
                        b[0] = 0; b[1] = 0; b[2] = (byte) (n >> 8); b[3] = (byte) n; b[4] = 4;
                        o.write(b, 0, n);
                        o.flush();
                        Thread.sleep(300);
                    } catch (Exception ignored) { }
                });
                t.start();
                SQLException e = fails(SQLException.class, () -> DriverManager.getConnection("jdbc:se://127.0.0.1:" + ss.getLocalPort() + "?logintimeout=3"));
                yes(e.getMessage().contains("accepts 6 to 7") && e.getMessage().contains("protocol 5"), e.getMessage());
            }
        });

        test("query timeout: a statement the server never finishes fails and closes the connection", () -> {
            try (ServerSocket ss = new ServerSocket(0)) {
                Thread t = new Thread(() -> {
                    try (Socket s = ss.accept()) {
                        OutputStream o = s.getOutputStream();
                        java.io.InputStream in = s.getInputStream();
                        o.write("RapidsSE".getBytes()); o.flush();
                        int[] answers = {2, 22, 38, 42};          // the connection dialog, then silence
                        for (int type : answers) {
                            byte[] h = new byte[8]; int got = 0; while (got < 8) got += in.read(h, got, 8 - got);
                            int len = ((h[2] & 0xFF) << 8 | (h[3] & 0xFF)) - 8; while (len > 0) len -= in.read(new byte[len]);
                            io.rocepool.rapidsse.jdbc.wire.CompactWriter w = new io.rocepool.rapidsse.jdbc.wire.CompactWriter(8);
                            if (type == 2) { w.i32(1, 5); w.string(2, "1.0-fake"); w.string(3, "fake"); }
                            if (type == 42) { w.string(1, "session"); w.i64(2, 1); }
                            byte[] b = w.finish(); int n = w.length();
                            b[0] = 0; b[1] = 0; b[2] = (byte) (n >> 8); b[3] = (byte) n; b[4] = (byte) type;
                            o.write(b, 0, n); o.flush();
                        }
                        Thread.sleep(8000);
                    } catch (Exception ignored) { }
                });
                t.setDaemon(true);
                t.start();
                Connection c = DriverManager.getConnection("jdbc:se://127.0.0.1:" + ss.getLocalPort() + "?logintimeout=3");
                eq("1.0-fake", c.getMetaData().getDatabaseProductVersion());
                Statement s = c.createStatement();
                s.setQueryTimeout(1);
                long t0 = System.currentTimeMillis();
                fails(SQLTimeoutException.class, () -> s.executeQuery("select 1 from t"));
                long ms = System.currentTimeMillis() - t0;
                yes(ms >= 900 && ms < 4000, "took " + ms + " ms");
                yes(c.isClosed(), "the connection is closed: the dialog cannot be resumed");
            }
        });

        // ------------------------------------------------------------------- statements, types
        test("DDL, LOAD and a SELECT of every type", () -> {
            try (Connection c = open(""); Statement s = c.createStatement()) {
                drop(s, "jt_types");
                eq(false, s.execute("create table jt_types ( a INTEGER NOT NULL, e TIMESTAMP, b VARCHAR(20), c DECIMAL(15,2), d DATE, f FLOAT, g BOOLEAN, h CHAR(5), i TIME )"));
                Path f = spool.resolve("types.tbl");
                Files.write(f, ("1|2026-12-22 08:00:00.123456|ab|12.50|2026-12-22|1.5|true|x|10:11:12|\n"
                        + "2|2026-12-22 08:00:01||||||||\n3|1999-01-02 03:04:05|\u65e5\u672c\u8a9e|-7.25|1999-01-02|-2.25|false|y|23:59:59|\n").getBytes("UTF-8"));
                eq(3, s.executeUpdate("load jt_types \"" + f + "\" <field_delimiter> = \"|\""));
                try (ResultSet r = s.executeQuery("select * from jt_types order by a")) {
                    ResultSetMetaData m = r.getMetaData();
                    eq(9, m.getColumnCount());
                    eq("a", m.getColumnName(1)); eq(Types.BIGINT, m.getColumnType(1)); eq("java.lang.Long", m.getColumnClassName(1));
                    eq(Types.TIMESTAMP, m.getColumnType(2)); eq(Types.VARCHAR, m.getColumnType(3)); eq(20, m.getPrecision(3));
                    eq(Types.DECIMAL, m.getColumnType(4)); eq(15, m.getPrecision(4)); eq(2, m.getScale(4));
                    eq(Types.DATE, m.getColumnType(5)); eq(Types.DOUBLE, m.getColumnType(6)); eq(Types.BOOLEAN, m.getColumnType(7)); eq(Types.TIME, m.getColumnType(9));
                    yes(r.isBeforeFirst(), "before first");
                    yes(r.next(), "row 1");
                    eq(1, r.getInt(1)); eq(1L, r.getLong("A")); eq(1L, r.getObject(1)); eq("1", r.getString(1)); eq((short) 1, r.getShort(1)); eq(true, r.getBoolean(1));
                    eq(Timestamp.valueOf("2026-12-22 08:00:00.123456"), r.getTimestamp(2)); eq("2026-12-22 08:00:00.123456", r.getString(2));
                    eq(LocalDateTime.of(2026, 12, 22, 8, 0, 0, 123456000), r.getObject(2, LocalDateTime.class)); eq(java.sql.Date.valueOf("2026-12-22"), r.getDate(2));
                    eq("ab", r.getString("b")); eq("ab", r.getObject(3));
                    eq(new BigDecimal("12.50"), r.getBigDecimal(4)); eq(12.5, r.getDouble(4)); eq(12, r.getInt(4)); eq("12.50", r.getString(4));
                    eq(java.sql.Date.valueOf("2026-12-22"), r.getDate(5)); eq(LocalDate.of(2026, 12, 22), r.getObject(5, LocalDate.class)); eq("2026-12-22", r.getString(5));
                    eq(1.5, r.getDouble(6)); eq(1.5f, r.getFloat(6)); eq(1.5, r.getObject(6)); eq(1, r.getInt(6));
                    eq(true, r.getBoolean(7)); eq(Boolean.TRUE, r.getObject(7)); eq("true", r.getString(7));
                    eq("x", r.getString(8));
                    eq(Time.valueOf("10:11:12"), r.getTime(9)); eq("10:11:12", r.getString(9));
                    yes(!r.wasNull(), "not null"); eq(1, r.getRow()); yes(r.isFirst(), "first");
                    fails(SQLException.class, () -> r.getInt(3));           // 'ab' is not a number
                    fails(SQLException.class, () -> r.getString(10));
                    fails(SQLException.class, () -> r.getString("nosuch"));
                    yes(r.next(), "row 2");
                    eq(null, r.getString(3)); yes(r.wasNull(), "null"); eq(0, r.getInt(4)); yes(r.wasNull(), "null"); eq(null, r.getObject(5)); eq(null, r.getTimestamp(5));
                    eq(false, r.getBoolean(7)); eq(null, r.getBigDecimal(4)); eq(null, r.getObject(9, java.time.LocalTime.class));
                    yes(r.next(), "row 3");
                    eq("\u65e5\u672c\u8a9e", r.getString(3)); eq(new BigDecimal("-7.25"), r.getBigDecimal(4)); eq(-2.25, r.getDouble(6)); eq(false, r.getBoolean(7));
                    yes(!r.next(), "end"); yes(r.isAfterLast(), "after last"); yes(!r.next(), "still the end");
                    fails(SQLException.class, () -> r.getInt(1));
                }
                fails(SQLFeatureNotSupportedException.class, () -> c.createStatement(ResultSet.TYPE_FORWARD_ONLY, ResultSet.CONCUR_UPDATABLE));
            }
        });
        test("aggregates, an empty result, a statement without a semicolon", () -> {
            try (Connection c = open(""); Statement s = c.createStatement()) {
                try (ResultSet r = s.executeQuery("select count(*), sum(c), avg(a), min(d), max(e) from jt_types;")) {
                    yes(r.next(), "one row"); eq(3L, r.getLong(1)); eq(new BigDecimal("5.25"), r.getBigDecimal(2)); eq(2, r.getInt(3));
                    eq(java.sql.Date.valueOf("1999-01-02"), r.getDate(4)); yes(!r.next(), "one row only");
                }
                try (ResultSet r = s.executeQuery("select a, b from jt_types where a > 100")) {
                    eq(2, r.getMetaData().getColumnCount()); yes(!r.next(), "no rows");
                }
                fails(SQLException.class, () -> s.executeQuery("drop table jt_nosuch_table_x"));
            }
        });
        test("errors: syntax, unknown table, at run time; the connection stays usable", () -> {
            try (Connection c = open(""); Statement s = c.createStatement()) {
                SQLException e = fails(SQLException.class, () -> s.execute("selec nothing"));
                eq("42000", e.getSQLState()); yes(e.getMessage().contains("EC_SYNTAX_ERROR"), e.getMessage()); yes(e.getErrorCode() != 0, "error code");
                e = fails(SQLException.class, () -> s.executeQuery("select * from jt_nosuch"));
                eq("42S02", e.getSQLState());
                ResultSet r = s.executeQuery("select a, 1/(a-1) from jt_types order by a");     // fails while rows are produced
                e = fails(SQLException.class, () -> { while (r.next()) r.getLong(2); });
                eq("22012", e.getSQLState());
                eq(3L, count(s, "jt_types"));
            }
        });
        test("a batched query: several results, getMoreResults", () -> {
            try (Connection c = open(""); Statement s = c.createStatement()) {
                drop(s, "jt_tmp");
                yes(s.execute("select a from jt_types where a = 1; create table jt_tmp ( k INTEGER NOT NULL ); select count(*) from jt_types; drop table jt_tmp;"), "first is a result set");
                ResultSet r1 = s.getResultSet(); yes(r1.next(), "row"); eq(1, r1.getInt(1));
                yes(!s.getMoreResults(), "second is an update count"); yes(r1.isClosed(), "first result set closed"); eq(0, s.getUpdateCount());
                yes(s.getMoreResults(), "third is a result set"); ResultSet r3 = s.getResultSet(); yes(r3.next(), "row"); eq(3, r3.getInt(1));
                yes(!s.getMoreResults(), "fourth is an update count"); eq(0, s.getUpdateCount());
                yes(!s.getMoreResults(), "the end"); eq(-1, s.getUpdateCount());
            }
        });
        test("a batched query that fails in the middle, with and without continuebatchonerror", () -> {
            String q = "select 1 from jt_types where a = 1; select * from jt_nosuch; select 2 from jt_types where a = 1;";
            try (Connection c = open(""); Statement s = c.createStatement()) {
                yes(s.execute(q), "first");
                fails(SQLException.class, () -> s.getMoreResults());
                yes(!s.getMoreResults(), "the batch ended at the error"); eq(-1, s.getUpdateCount());
                eq(3L, count(s, "jt_types"));
            }
            try (Connection c = open("continuebatchonerror=true"); Statement s = c.createStatement()) {
                yes(s.execute(q), "first");
                fails(SQLException.class, () -> s.getMoreResults());
                yes(s.getMoreResults(), "the third statement still ran"); ResultSet r = s.getResultSet(); yes(r.next(), "row"); eq(2, r.getInt(1));
                yes(!s.getMoreResults(), "end");
            }
        });
        test("Statement.addBatch / executeBatch and BatchUpdateException", () -> {
            try (Connection c = open(""); Statement s = c.createStatement()) {
                drop(s, "jt_b1"); drop(s, "jt_b2");
                s.addBatch("create table jt_b1 ( k INTEGER NOT NULL )"); s.addBatch("create table jt_b2 ( k INTEGER NOT NULL )"); s.addBatch("drop table jt_b1;");
                eq(3, s.executeBatch().length);
                eq(0, s.executeBatch().length);
                s.addBatch("drop table jt_b2"); s.addBatch("drop table jt_b2"); s.addBatch("create table jt_b1 ( k INTEGER NOT NULL )");
                BatchUpdateException e = fails(BatchUpdateException.class, () -> s.executeBatch());
                eq(1, e.getUpdateCounts().length);
                eq(0L, count(s, "jt_types") - 3);
            }
        });
        test("a large result arrives in blocks; statements interleaved on one connection", () -> {
            try (Connection c = open("rowsperrowdataresponse=500"); Statement s = c.createStatement()) {
                drop(s, "jt_big");
                s.execute("create table jt_big ( k INTEGER NOT NULL, v VARCHAR(30), n DECIMAL(12,3) )");
                StringBuilder b = new StringBuilder();
                for (int i = 1; i <= 60000; i++) b.append(i).append("|value ").append(i).append('|').append(i).append(".125|\n");
                Path f = spool.resolve("big.tbl"); Files.write(f, b.toString().getBytes());
                eq(60000, s.executeUpdate("load jt_big \"" + f + "\" <field_delimiter> = \"|\";"));
                long sum = 0; int n = 0;
                try (ResultSet r = s.executeQuery("select k, v, n from jt_big")) {
                    while (r.next()) { n++; sum += r.getLong(1); if (n == 1) yes(r.getString(2).startsWith("value "), "text"); }
                }
                eq(60000, n); eq(60000L * 60001 / 2, sum);
                // a second statement on the connection while the first still has rows to read: none is lost
                ResultSet outer = s.executeQuery("select k from jt_big");
                long seen = 0, inner = 0;
                try (Statement s2 = c.createStatement()) {
                    while (outer.next()) {
                        seen++;
                        if (seen == 700 || seen == 30000) { inner += count(s2, "jt_big"); yes(c.isValid(5), "valid in between"); }
                    }
                }
                eq(60000L, seen); eq(120000L, inner);
                // a result set abandoned half way, by closing it and by running the statement again
                ResultSet half = s.executeQuery("select k from jt_big");
                for (int i = 0; i < 700; i++) yes(half.next(), "row " + i);
                half.close();
                half = s.executeQuery("select k from jt_big");
                yes(half.next(), "row");
                try (ResultSet again = s.executeQuery("select count(*) from jt_big")) { yes(again.next(), "row"); eq(60000L, again.getLong(1)); }
                yes(half.isClosed(), "running the statement again closes its result set");
                s.setMaxRows(25); n = 0;
                try (ResultSet r = s.executeQuery("select k from jt_big")) { while (r.next()) n++; }
                eq(25, n);
                s.setMaxRows(0);
            }
            try (Connection c = open("maxrowstoreturn=10"); Statement s = c.createStatement(); ResultSet r = s.executeQuery("select k from jt_big")) {
                int n = 0; while (r.next()) n++; eq(10, n);
            }
        });

        // ------------------------------------------------------------------ prepared statements
        test("PreparedStatement: parameters of every type", () -> {
            try (Connection c = open("")) {
                try (PreparedStatement p = c.prepareStatement("select a from jt_types where a = ? and b = ? and c = ? and d = ? and e >= ? and f < ? and g = ? and i = ?")) {
                    eq(8, p.getParameterMetaData().getParameterCount());
                    fails(SQLException.class, () -> p.executeQuery());           // nothing set yet
                    p.setInt(1, 1); p.setString(2, "ab"); p.setBigDecimal(3, new BigDecimal("12.50")); p.setDate(4, java.sql.Date.valueOf("2026-12-22"));
                    p.setTimestamp(5, Timestamp.valueOf("2026-12-22 08:00:00.1")); p.setDouble(6, 2.5); p.setBoolean(7, true); p.setTime(8, Time.valueOf("10:11:12"));
                    try (ResultSet r = p.executeQuery()) { yes(r.next(), "the row matches"); eq(1, r.getInt(1)); yes(!r.next(), "one row"); }
                    p.setObject(1, 3L); p.setObject(2, "\u65e5\u672c\u8a9e"); p.setObject(3, new BigDecimal("-7.25")); p.setObject(4, LocalDate.of(1999, 1, 2));
                    p.setObject(5, LocalDateTime.of(1999, 1, 2, 3, 4, 5)); p.setObject(6, 0.0f); p.setObject(7, false); p.setObject(8, java.time.LocalTime.of(23, 59, 59));
                    try (ResultSet r = p.executeQuery()) { yes(r.next(), "the row matches"); eq(3, r.getInt(1)); }
                    fails(SQLException.class, () -> p.setInt(9, 1));
                }
                try (PreparedStatement p = c.prepareStatement("select a, '?' from jt_types where b is null and a = ? -- is this a marker?\n order by a /* nor this ? */")) {
                    eq(1, p.getParameterMetaData().getParameterCount());
                    p.setLong(1, 2);
                    try (ResultSet r = p.executeQuery()) { yes(r.next(), "row"); eq(2, r.getInt(1)); eq("?", r.getString(2)); }
                }
                try (PreparedStatement p = c.prepareStatement("select a from jt_types where a = ? or a = ? order by a")) {
                    p.setObject(1, "1", Types.INTEGER); p.setNull(2, Types.INTEGER);
                    try (ResultSet r = p.executeQuery()) { yes(r.next(), "row"); eq(1, r.getInt(1)); yes(!r.next(), "a = NULL matches nothing"); }
                }
            }
        });
        test("PreparedStatement: a quote or backslash in a string is refused, not sent", () -> {
            try (Connection c = open(""); PreparedStatement p = c.prepareStatement("select a from jt_types where b = ?")) {
                p.setString(1, "it's");
                SQLException e = fails(SQLException.class, () -> p.executeQuery());
                yes(e.getMessage().contains("single quote") && e.getMessage().contains("unsafestringliterals"), e.getMessage());
                p.setString(1, "a\\b");
                fails(SQLException.class, () -> p.executeQuery());
                p.setString(1, "ab");
                try (ResultSet r = p.executeQuery()) { yes(r.next(), "the connection and statement still work"); }
            }
        });
        test("PreparedStatement.executeBatch of statements that are not INSERT", () -> {
            try (Connection c = open(""); Statement s = c.createStatement()) {
                drop(s, "jt_p1"); drop(s, "jt_p2");
                s.execute("create table jt_p1 ( k INTEGER NOT NULL )"); s.execute("create table jt_p2 ( k INTEGER NOT NULL )");
            }
            try (Connection c = open("continuebatchonerror=true"); Statement s = c.createStatement()) {
                s.addBatch("drop table jt_p1"); s.addBatch("drop table jt_p1"); s.addBatch("drop table jt_p2");
                BatchUpdateException e = fails(BatchUpdateException.class, () -> s.executeBatch());
                eq(3, e.getUpdateCounts().length); eq(Statement.EXECUTE_FAILED, e.getUpdateCounts()[1]);
                fails(SQLException.class, () -> count(s, "jt_p2"));          // the third statement ran: the table is gone
            }
        });

        // ------------------------------------------------------------------------- INSERT as LOAD
        test("INSERT without a spool directory explains what to set", () -> {
            try (Connection c = open(""); Statement s = c.createStatement()) {
                SQLFeatureNotSupportedException e = fails(SQLFeatureNotSupportedException.class, () -> s.executeUpdate("insert into jt_types values (9, null, null, null, null, null, null, null, null)"));
                yes(e.getMessage().contains("insertspooldir"), e.getMessage());
            }
        });
        String sp = "insertspooldir='" + spool + "'";
        test("INSERT ... VALUES with literals: several rows, a column list, every type", () -> {
            try (Connection c = open(sp); Statement s = c.createStatement()) {
                drop(s, "jt_ins");
                s.execute("create table jt_ins ( a INTEGER NOT NULL, e TIMESTAMP, b VARCHAR(40), c DECIMAL(15,2), d DATE, f FLOAT, g BOOLEAN, i TIME )");
                eq(2, s.executeUpdate("INSERT INTO jt_ins VALUES (1, TIMESTAMP '2026-12-22 08:00:00.5', 'one', 1.25, DATE '2026-12-22', 1.5e0, TRUE, TIME '01:02:03'), (2, NULL, 'two', -2, NULL, -.5, false, NULL);"));
                eq(1, s.executeUpdate("insert into jt_ins (b, A, g) values ('three', 3, true)"));
                try (ResultSet r = s.executeQuery("select * from jt_ins order by a")) {
                    yes(r.next(), "1"); eq(Timestamp.valueOf("2026-12-22 08:00:00.5"), r.getTimestamp(2)); eq("one", r.getString(3)); eq(new BigDecimal("1.25"), r.getBigDecimal(4));
                    eq(java.sql.Date.valueOf("2026-12-22"), r.getDate(5)); eq(1.5, r.getDouble(6)); eq(true, r.getBoolean(7)); eq(Time.valueOf("01:02:03"), r.getTime(8));
                    yes(r.next(), "2"); eq(null, r.getTimestamp(2)); eq(new BigDecimal("-2.00"), r.getBigDecimal(4)); eq(-0.5, r.getDouble(6)); eq(false, r.getBoolean(7));
                    yes(r.next(), "3"); eq("three", r.getString(3)); eq(null, r.getBigDecimal(4)); eq(true, r.getBoolean(7)); yes(!r.next(), "3 rows");
                }
                fails(SQLFeatureNotSupportedException.class, () -> s.executeUpdate("insert into jt_ins select * from jt_ins"));
                fails(SQLFeatureNotSupportedException.class, () -> s.executeUpdate("insert into jt_ins values (1 + 1, null, null, null, null, null, null, null)"));
                fails(SQLException.class, () -> s.executeUpdate("insert into jt_ins (a, nosuch) values (1, 2)"));
                fails(SQLException.class, () -> s.executeUpdate("insert into jt_nosuch (a) values (1)"));
                eq(3L, count(s, "jt_ins"));
                eq(0, spoolFiles());
            }
        });
        test("INSERT through a PreparedStatement: characters LOAD must escape", () -> {
            String[] texts = {"it's", "a\\b", "pipe|in", "line one\nline two", "tab\there", "\u65e5\u672c\u8a9e \u00e9\u00e8", "back\\\\two", "\"quoted\"", "trailing\\", "'single'", "\"", "'", "  spaces  ", "say \"hi\" there"};
            try (Connection c = open(sp); Statement s = c.createStatement()) {
                s.execute("truncate jt_ins");
                try (PreparedStatement p = c.prepareStatement("insert into jt_ins (a, b, e, c) values (?, ?, ?, ?)")) {
                    for (int i = 0; i < texts.length; i++) {
                        p.setInt(1, i); p.setString(2, texts[i]); p.setTimestamp(3, Timestamp.valueOf("2026-01-01 00:00:" + (10 + i))); p.setBigDecimal(4, new BigDecimal(i + ".5"));
                        eq(1, p.executeUpdate());
                    }
                    p.setInt(1, 100); p.setNull(2, Types.VARCHAR); p.setObject(3, null); p.setObject(4, null);
                    eq(1, p.executeUpdate());
                }
                try (ResultSet r = s.executeQuery("select a, b, c from jt_ins order by a")) {
                    for (int i = 0; i < texts.length; i++) { yes(r.next(), "row " + i); eq(texts[i], r.getString(2)); eq(new BigDecimal(i + ".50"), r.getBigDecimal(3)); }
                    yes(r.next(), "null row"); eq(null, r.getString(2)); eq(null, r.getBigDecimal(3)); yes(!r.next(), "end");
                }
            }
        });
        test("INSERT batch of 20000 rows is one LOAD", () -> {
            try (Connection c = open(sp); Statement s = c.createStatement()) {
                s.execute("truncate jt_ins");
                long t0 = System.currentTimeMillis();
                try (PreparedStatement p = c.prepareStatement("insert into jt_ins (a, e, b, c, g) values (?, ?, ?, ?, ?)")) {
                    for (int i = 0; i < 20000; i++) {
                        p.setLong(1, i); p.setTimestamp(2, new Timestamp(1766000000000L + i)); p.setString(3, "agent-" + (i % 7)); p.setBigDecimal(4, BigDecimal.valueOf(i, 2)); p.setBoolean(5, i % 2 == 0);
                        p.addBatch();
                    }
                    int[] counts = p.executeBatch();
                    eq(20000, counts.length); eq(1, counts[0]); eq(1, counts[19999]);
                    eq(0, p.executeBatch().length);
                }
                System.out.print("      (20000 rows in " + (System.currentTimeMillis() - t0) + " ms) ");
                eq(20000L, count(s, "jt_ins"));
                try (ResultSet r = s.executeQuery("select b, count(*), sum(c) from jt_ins group by b order by b")) {
                    int groups = 0; long rows = 0; while (r.next()) { groups++; rows += r.getLong(2); }
                    eq(7, groups); eq(20000L, rows);
                }
                eq(0, spoolFiles());
            }
        });
        test("INSERT: values RapidsSE would drop, cut or change are refused before anything is sent", () -> {
            try (Connection c = open(sp); Statement s = c.createStatement()) {
                drop(s, "jt_lim");
                s.execute("create table jt_lim ( k INTEGER NOT NULL, i INTEGER, d DECIMAL(19,2), f FLOAT, dt DATE, ts TIMESTAMP, v VARCHAR(8), b BOOLEAN, n VARCHAR(5) NOT NULL )");
                try (PreparedStatement p = c.prepareStatement("insert into jt_lim values (?,?,?,?,?,?,?,?,?)")) {
                    Object[][] good = {
                        {1L, 9223372036854775806L, new BigDecimal("99999999999999.99"), 1.7976931348623157E308, LocalDate.of(1900, 1, 1), LocalDateTime.of(1900, 1, 1, 0, 0), "abcdefgh", true, "x"},
                        {2L, -9223372036854775806L, new BigDecimal("-99999999999999.99"), -2.2250738585072014E-308, LocalDate.of(2155, 12, 31), LocalDateTime.of(2155, 12, 31, 23, 59, 59, 999999000), "\u65e5\u672c", false, "y"},
                        {3L, null, new BigDecimal("1.005"), 0.0, null, null, null, null, "z"}};
                    for (Object[] row : good) { for (int i = 0; i < row.length; i++) p.setObject(i + 1, row[i]); p.addBatch(); }
                    eq(3, p.executeBatch().length);
                    Object[][] bad = {
                        {9L, Long.MAX_VALUE, null, null, null, null, null, null, "x"}, {9L, Long.MIN_VALUE, null, null, null, null, null, null, "x"},
                        {9L, null, new BigDecimal("999999999999999.99"), null, null, null, null, null, "x"},     // 17 digits
                        {9L, null, null, 4.9E-324, null, null, null, null, "x"},
                        {9L, null, null, null, LocalDate.of(1899, 12, 31), null, null, null, "x"}, {9L, null, null, null, LocalDate.of(50, 6, 1), null, null, null, "x"},
                        {9L, null, null, null, LocalDate.of(2156, 1, 1), null, null, null, "x"}, {9L, null, null, null, null, LocalDateTime.of(9999, 12, 31, 0, 0), null, null, "x"},
                        {9L, null, null, null, null, null, "abcdefghi", null, "x"}, {9L, null, null, null, null, null, "\u65e5\u672c\u8a9e", null, "x"},   // 9 bytes each
                        {9L, null, null, null, null, null, null, null, null}, {9L, null, null, null, null, null, null, null, ""},                // NOT NULL
                        {null, null, null, null, null, null, null, null, "x"}, {9L, "1.5", null, null, null, null, null, null, "x"}, {9L, null, "abc", null, null, null, null, null, "x"}};
                    fails(SQLException.class, () -> p.setDouble(4, Double.NaN));                    // refused as soon as it is set
                    fails(SQLException.class, () -> p.setObject(4, Double.POSITIVE_INFINITY));
                    for (Object[] row : bad) {
                        for (int i = 0; i < row.length; i++) p.setObject(i + 1, row[i]);
                        SQLException e = fails(SQLException.class, () -> p.executeUpdate());
                        yes(e.getMessage().startsWith("row 1, column "), e.getMessage());
                    }
                    // one bad row in a batch: the whole batch is refused, nothing is loaded
                    for (int r = 0; r < 100; r++) { p.setLong(1, 100 + r); for (int i = 2; i <= 8; i++) p.setObject(i, null); p.setString(9, r == 57 ? "toolong" : "ok"); p.addBatch(); }
                    SQLException e = fails(SQLException.class, () -> p.executeBatch());
                    yes(e.getMessage().contains("row 58, column n"), e.getMessage());
                }
                fails(SQLException.class, () -> s.executeUpdate("insert into jt_lim (i) values (1)"));              // k and n are NOT NULL
                fails(SQLException.class, () -> s.executeUpdate("insert into jt_lim values (1, 2)"));              // too few values
                eq(3L, count(s, "jt_lim"));
                try (ResultSet r = s.executeQuery("select * from jt_lim order by k")) {
                    yes(r.next(), "1"); eq(9223372036854775806L, r.getLong(2)); eq(new BigDecimal("99999999999999.99"), r.getBigDecimal(3)); eq(1.7976931348623157E308, r.getDouble(4));
                    eq(LocalDate.of(1900, 1, 1), r.getObject(5, LocalDate.class)); eq(LocalDateTime.of(1900, 1, 1, 0, 0), r.getObject(6, LocalDateTime.class)); eq("abcdefgh", r.getString(7));
                    yes(r.next(), "2"); eq(-9223372036854775806L, r.getLong(2)); eq(new BigDecimal("-99999999999999.99"), r.getBigDecimal(3)); eq(-2.2250738585072014E-308, r.getDouble(4));
                    eq(LocalDate.of(2155, 12, 31), r.getObject(5, LocalDate.class)); eq(LocalDateTime.of(2155, 12, 31, 23, 59, 59, 999999000), r.getObject(6, LocalDateTime.class)); eq("\u65e5\u672c", r.getString(7));
                    yes(r.next(), "3"); eq(new BigDecimal("1.01"), r.getBigDecimal(3)); eq(null, r.getObject(2));
                }
                drop(s, "jt_lim");
            }
        });
        test("Statement batch with INSERT statements", () -> {
            try (Connection c = open(sp); Statement s = c.createStatement()) {
                s.execute("truncate jt_ins");
                s.addBatch("insert into jt_ins (a, b) values (1, 'x')"); s.addBatch("insert into jt_ins (a, b) values (2, 'y'), (3, 'z')");
                eq(Arrays.asList(1, 2), Arrays.asList(s.executeBatch()[0], 2));
                eq(3L, count(s, "jt_ins"));
            }
        });
        test("INSERT keeps the word null as text, and a text at the engine's 4000-byte limit; one byte more is refused", () -> {
            try (Connection c = open(sp); Statement s = c.createStatement()) {
                drop(s, "jt_txt");
                s.execute("create table jt_txt ( k INTEGER NOT NULL, v VARCHAR(8000) )");
                String full = "\u957f".repeat(1333) + "a";
                try (PreparedStatement p = c.prepareStatement("insert into jt_txt values (?, ?)")) {
                    int k = 0;
                    for (String v : new String[] {"null", "NULL", "Null", "nulls", "\\N", null, full}) { p.setInt(1, ++k); p.setString(2, v); p.addBatch(); }
                    p.executeBatch();
                    p.setInt(1, 99); p.setString(2, full + "b");
                    fails(SQLException.class, p::executeUpdate);
                }
                try (ResultSet r = s.executeQuery("select v from jt_txt order by k")) {
                    for (String want : new String[] {"null", "NULL", "Null", "nulls", "\\N", null, full}) { yes(r.next(), "row"); eq(want, r.getString(1)); }
                    yes(!r.next(), "7 rows: the refused one is not there");
                }
                drop(s, "jt_txt");
            }
        });
        test("two connections: one inserts in batches while the other reads live", () -> {
            try (Connection w = open(sp); Connection r = open(""); Statement ws = w.createStatement()) {
                ws.execute("truncate jt_ins");
                AtomicBoolean stop = new AtomicBoolean(); AtomicLong written = new AtomicLong(); List<Throwable> errs = new ArrayList<>();
                Thread writer = new Thread(() -> {
                    try (PreparedStatement p = w.prepareStatement("insert into jt_ins (a, b, c) values (?, ?, ?)")) {
                        long id = 0;
                        while (!stop.get()) {
                            for (int i = 0; i < 200; i++) { p.setLong(1, ++id); p.setString(2, "pod-" + (id % 5)); p.setBigDecimal(3, BigDecimal.ONE); p.addBatch(); }
                            p.executeBatch();
                            written.set(id);
                        }
                    } catch (Throwable e) { synchronized (errs) { errs.add(e); } }
                });
                writer.start();
                long last = 0; int grew = 0, polls = 0;
                long end = System.currentTimeMillis() + 4000;
                try (PreparedStatement q = r.prepareStatement("select b, count(*) from jt_ins where a > ? group by b")) {
                    while (System.currentTimeMillis() < end) {
                        q.setInt(1, 0);
                        long n = 0;
                        try (ResultSet rs = q.executeQuery()) { while (rs.next()) n += rs.getLong(2); }
                        polls++;
                        if (n > last) grew++;
                        yes(n >= last, "the count never goes back");
                        last = n;
                        Thread.sleep(100);
                    }
                }
                stop.set(true); writer.join(20000);
                yes(errs.isEmpty(), "writer: " + errs);
                yes(grew >= 3, "the reader saw new rows only " + grew + " times in " + polls + " polls");
                eq(written.get(), count(ws, "jt_ins"));
                System.out.print("      (" + written.get() + " rows, " + polls + " polls, " + grew + " saw new rows) ");
            }
        });

        // ------------------------------------------------------------------- connection, metadata
        test("Connection: validity, close, use after close, transactions", () -> {
            Connection c = open("");
            yes(c.isValid(3), "valid"); yes(c.getAutoCommit(), "auto-commit");
            eq(Connection.TRANSACTION_NONE, c.getTransactionIsolation()); eq("rapids", c.getCatalog()); eq("public", c.getSchema());
            c.setAutoCommit(false); yes(c.getWarnings() != null, "a warning says there are no transactions");
            c.commit(); c.rollback();                                   // nothing ran: nothing to undo
            Statement s = c.createStatement(); count(s, "jt_types");
            fails(SQLException.class, () -> c.rollback());             // something ran: it cannot be undone
            c.commit();
            fails(SQLFeatureNotSupportedException.class, () -> c.prepareCall("call x()"));
            fails(SQLFeatureNotSupportedException.class, () -> c.setSavepoint());
            ResultSet r = s.executeQuery("select a from jt_types");
            c.close(); c.close();
            yes(c.isClosed(), "closed"); yes(!c.isValid(1), "not valid");
            fails(SQLException.class, () -> s.executeQuery("select a from jt_types"));
            fails(SQLException.class, () -> c.createStatement());
        });
        test("Statement: close, closeOnCompletion, timeouts, unwrap", () -> {
            try (Connection c = open("")) {
                Statement s = c.createStatement();
                s.closeOnCompletion(); s.setQueryTimeout(30); eq(30, s.getQueryTimeout());
                ResultSet r = s.executeQuery("select a from jt_types");
                yes(r.next(), "row"); r.close(); yes(s.isClosed(), "closed with its result set");
                Statement s2 = c.createStatement(ResultSet.TYPE_SCROLL_INSENSITIVE, ResultSet.CONCUR_READ_ONLY);
                eq(ResultSet.TYPE_SCROLL_INSENSITIVE, s2.getResultSetType());
                ResultSet r2 = s2.executeQuery("select a from jt_types");
                fails(SQLFeatureNotSupportedException.class, () -> r2.previous());
                fails(SQLFeatureNotSupportedException.class, () -> r2.updateInt(1, 1));
                yes(s2.isWrapperFor(Statement.class), "wrapper"); yes(s2.unwrap(Statement.class) == s2, "unwrap");
                fails(SQLFeatureNotSupportedException.class, () -> s2.cancel());
                s2.close(); yes(r2.isClosed(), "result set closed with its statement");
                c.setNetworkTimeout(Runnable::run, 20000); eq(20000, c.getNetworkTimeout());
                try (Statement s3 = c.createStatement()) { eq(3L, count(s3, "jt_types")); }
            }
        });
        test("DatabaseMetaData: product, tables, columns, indexes, types", () -> {
            try (Connection c = open(""); Statement s = c.createStatement()) {
                drop(s, "jt_idx");
                s.execute("create table jt_idx ( k INTEGER NOT NULL, name VARCHAR(30), amount DECIMAL(10,2) NOT NULL )");
                s.execute("create index IxJt_name on jt_idx(name)");
                DatabaseMetaData m = c.getMetaData();
                eq("RapidsSE", m.getDatabaseProductName()); yes(m.getDatabaseProductVersion().matches("\\d+\\.\\d+.*"), m.getDatabaseProductVersion());
                yes(m.getDatabaseMajorVersion() >= 1, "major version"); eq("2.0.1", m.getDriverVersion()); eq(url, m.getURL());
                yes(!m.supportsTransactions(), "no transactions"); yes(m.supportsBatchUpdates(), "batches");
                List<String> tables = new ArrayList<>(), types = new ArrayList<>();
                try (ResultSet r = m.getTables(null, null, "jt\\_%", null)) { while (r.next()) { tables.add(r.getString("TABLE_NAME")); types.add(r.getString("TABLE_TYPE")); eq("rapids", r.getString(1)); eq("public", r.getString("TABLE_SCHEM")); } }
                yes(tables.contains("jt_idx") && tables.contains("jt_types"), tables.toString());
                eq(tables.size(), new java.util.HashSet<>(tables).size());               // each table once
                yes(!types.contains("SYSTEM TABLE"), types.toString());
                try (ResultSet r = m.getTables(null, null, "%", new String[] {"SYSTEM TABLE"})) { List<String> sys = new ArrayList<>(); while (r.next()) sys.add(r.getString(3)); yes(sys.contains("columns") && !sys.contains("jt_idx"), sys.toString()); }
                try (ResultSet r = m.getTables("nosuchcatalog", null, "%", null)) { yes(!r.next(), "no tables in an unknown catalog"); }
                try (ResultSet r = m.getColumns(null, null, "JT_IDX", "%")) {
                    yes(r.next(), "k"); eq("k", r.getString("COLUMN_NAME")); eq(Types.BIGINT, r.getInt("DATA_TYPE")); eq(1, r.getInt("ORDINAL_POSITION")); eq("NO", r.getString("IS_NULLABLE"));
                    yes(r.next(), "name"); eq("name", r.getString(4)); eq(Types.VARCHAR, r.getInt(5)); eq(30, r.getInt("COLUMN_SIZE")); eq("YES", r.getString("IS_NULLABLE"));
                    yes(r.next(), "amount"); eq("DECIMAL", r.getString("TYPE_NAME")); eq(10, r.getInt("COLUMN_SIZE")); eq(2, r.getInt("DECIMAL_DIGITS")); eq(DatabaseMetaData.columnNoNulls, r.getInt("NULLABLE"));
                    yes(!r.next(), "three columns");
                }
                try (ResultSet r = m.getIndexInfo(null, null, "jt_idx", false, true)) { yes(r.next(), "an index"); eq("IxJt_name", r.getString("INDEX_NAME")); eq("name", r.getString("COLUMN_NAME")); eq(1, r.getInt("ORDINAL_POSITION")); yes(!r.next(), "one index column"); }
                try (ResultSet r = m.getSchemas()) { yes(r.next(), "a schema"); eq("public", r.getString(1)); }
                try (ResultSet r = m.getCatalogs()) { yes(r.next(), "a catalog"); eq("rapids", r.getString(1)); }
                try (ResultSet r = m.getTypeInfo()) { int n = 0; while (r.next()) n++; yes(n >= 8, "types"); }
                try (ResultSet r = m.getPrimaryKeys(null, null, "jt_idx")) { eq(6, r.getMetaData().getColumnCount()); yes(!r.next(), "no primary keys"); }
                try (ResultSet r = m.getTableTypes()) { int n = 0; while (r.next()) n++; eq(3, n); }
            }
        });
        test("many statements on one connection, many connections", () -> {
            try (Connection c = open("")) {
                for (int i = 0; i < 300; i++)
                    try (PreparedStatement p = c.prepareStatement("select a from jt_types where a = ?")) { p.setInt(1, 1 + i % 3); try (ResultSet r = p.executeQuery()) { yes(r.next(), "row"); eq(1 + i % 3, r.getInt(1)); } }
            }
            for (int i = 0; i < 40; i++) try (Connection c = open(""); Statement s = c.createStatement()) { eq(3L, count(s, "jt_types")); }
        });
        test("clean up", () -> {
            try (Connection c = open(""); Statement s = c.createStatement()) {
                for (String t : new String[] {"jt_types", "jt_big", "jt_ins", "jt_idx", "jt_b1", "jt_b2", "jt_p1", "jt_p2", "jt_tmp"}) drop(s, t);
            }
            try (java.util.stream.Stream<Path> files = Files.list(spool)) { files.forEach(p -> p.toFile().delete()); }
            Files.deleteIfExists(spool);
        });

        System.out.println();
        System.out.println(passed + " passed, " + failed + " failed" + (failed > 0 ? ": " + failures : ""));
        System.exit(failed == 0 ? 0 : 1);
    }

    static int spoolFiles() throws Exception {
        try (java.util.stream.Stream<Path> files = Files.list(spool)) { return (int) files.filter(p -> p.getFileName().toString().startsWith("sejdbc-")).count(); }
    }
}

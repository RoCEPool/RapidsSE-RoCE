package io.rocepool.rapidsse.jdbc;

import io.rocepool.rapidsse.jdbc.wire.Channel;
import io.rocepool.rapidsse.jdbc.wire.CompactReader;
import io.rocepool.rapidsse.jdbc.wire.CompactWriter;
import io.rocepool.rapidsse.jdbc.wire.Msg;

import java.io.IOException;
import java.net.SocketTimeoutException;
import java.sql.DatabaseMetaData;
import java.sql.PreparedStatement;
import java.sql.ResultSet;
import java.sql.SQLClientInfoException;
import java.sql.SQLException;
import java.sql.SQLNonTransientConnectionException;
import java.sql.SQLTimeoutException;
import java.sql.SQLWarning;
import java.sql.Statement;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Properties;
import java.util.concurrent.Executor;

/**
 * A connection to one RapidsSE node. The wireline protocol runs one dialog at a time, so every
 * exchange with the server happens under the lock of this object.
 */
final class SeConnection extends BaseConnection {
    final Config cfg;
    final String url;
    private Channel ch;
    Msg.Compatible server;
    String host;
    int port;
    private boolean closed;
    private boolean autoCommit = true, readOnly;
    /** a statement ran since the last commit(): rollback() cannot undo it */
    private boolean dirty;
    private SQLWarning warnings;
    private QueryRun active;
    private int networkTimeoutMillis;
    private final Properties clientInfo = new Properties();
    /** column names per table, in table order (for INSERT with a column list); cleared by DDL */
    final Map<String, List<Col>> tableColumns = new HashMap<>();

    /** A column of a table, as the system table `columns` describes it. */
    static final class Col {
        final String name, type;
        final int scale, length;
        final boolean nullable;

        Col(String name, String type, int scale, int length, boolean nullable) {
            this.name = name;
            this.type = type;
            this.scale = scale;
            this.length = length;
            this.nullable = nullable;
        }
    }

    SeConnection(Config cfg, String url) throws SQLException {
        this.cfg = cfg;
        this.url = url;
        // any node serves any query: start at a random one, then try the others in turn
        List<String[]> order = new ArrayList<>(cfg.hosts);
        Collections.shuffle(order);
        int timeout = cfg.loginTimeoutSeconds > 0 ? cfg.loginTimeoutSeconds * 1000
                : java.sql.DriverManager.getLoginTimeout() * 1000;
        SQLException first = null;
        for (String[] h : order) {
            try {
                login(h[0], Integer.parseInt(h[1]), timeout);
                return;
            } catch (SQLException e) {
                if (first == null) first = e; else first.setNextException(e);
            }
        }
        throw first;
    }

    private void login(String h, int p, int timeoutMillis) throws SQLException {
        Channel c = null;
        try {
            c = new Channel(h, p, timeoutMillis, cfg.tcpNoDelay);
            // 1. protocol compatibility
            CompactWriter w = c.message();
            w.i32(1, Msg.PROTOCOL_VERSION);
            w.string(2, Driver.NAME + " " + Driver.VERSION);
            c.send(Msg.PROTOCOL_COMPATIBLE_REQUEST, w);
            int t = c.read();
            if (t == Msg.PROTOCOL_INCOMPATIBLE_RESPONSE)
                throw new SQLNonTransientConnectionException("RapidsSE at " + h + ":" + p + ": " + Msg.incompatible(c.reader()), "08004");
            if (t != Msg.PROTOCOL_COMPATIBLE_RESPONSE) throw unexpected(c, t, "the protocol compatibility check");
            Msg.Compatible srv = Msg.compatible(c.reader());
            // 2. tunnel (clear text is the only one), 3. authentication (accepted as it is), 4. session
            c.send(Msg.CLEAR_TEXT_TUNNEL_REQUEST, c.message());
            expect(c, Msg.TUNNEL_SUPPORTED_RESPONSE, "the tunnel request");
            w = c.message();
            w.string(1, cfg.user);
            w.string(2, cfg.password);
            c.send(Msg.PLAIN_AUTHENTICATION_REQUEST, w);
            expect(c, Msg.AUTHENTICATION_OK_RESPONSE, "the authentication request");
            c.send(Msg.SESSION_CHANGE_REQUEST, c.message());
            expect(c, Msg.SESSION_CHANGE_RESPONSE, "the session request");
            c.setReadTimeout(0);
            ch = c;
            server = srv;
            host = h;
            port = p;
        } catch (IOException e) {
            if (c != null) c.close();
            String why = e instanceof SocketTimeoutException ? "no answer within " + timeoutMillis + " ms" : String.valueOf(e.getMessage());
            throw new SQLNonTransientConnectionException("cannot connect to RapidsSE at " + h + ":" + p + ": " + why, "08001", e);
        } catch (SQLException e) {
            if (c != null) c.close();
            throw e;
        }
    }

    /** Reads until the wanted message, collecting warnings on the way. */
    private void expect(Channel c, int wanted, String what) throws IOException, SQLException {
        while (true) {
            int t = c.read();
            if (t == wanted) return;
            if (t == Msg.WARNING_RESPONSE) { addWarning(warning(Msg.error(c.reader()))); continue; }
            throw unexpected(c, t, what);
        }
    }

    private static SQLException unexpected(Channel c, int t, String what) throws IOException {
        if (t == Msg.ERROR_RESPONSE) return error(Msg.error(c.reader()));
        return new SQLNonTransientConnectionException("RapidsSE answered " + what + " with " + Msg.typeName(t), "08S01");
    }

    static SQLException error(Msg.ServerError e) {
        String state = e.sqlState != null && !e.sqlState.isEmpty() ? e.sqlState : stateFor(e.text);
        return new SQLException(e.text, state, e.code);
    }

    /** RapidsSE sends no SQLSTATE: one is derived from the error class in its message. */
    private static String stateFor(String text) {
        if (text.contains("EC_SYNTAX_ERROR")) return "42000";
        if (text.contains("EC_NO_SUCH_TABLE") || text.contains("No such table")) return "42S02";
        if (text.contains("EC_SEMANTIC_ERROR")) return "42000";
        if (text.contains("EC_DIVIDE_BY_ZERO")) return "22012";
        return "HY000";
    }

    static SQLWarning warning(Msg.ServerError e) {
        return new SQLWarning(e.text, e.sqlState != null && !e.sqlState.isEmpty() ? e.sqlState : "01000", e.code);
    }

    synchronized void addWarning(SQLWarning w) {
        if (warnings == null) warnings = w; else warnings.setNextWarning(w);
    }

    void checkOpen() throws SQLException {
        if (closed) throw new SQLNonTransientConnectionException("the connection to RapidsSE is closed", "08003");
    }

    /** The connection is unusable after an I/O error: the dialog state is not known any more. */
    private SQLException broken(IOException e, boolean queryTimeout) {
        closed = true;
        active = null;
        if (ch != null) ch.close();
        if (e instanceof SocketTimeoutException)
            return new SQLTimeoutException((queryTimeout ? "the statement did not finish within its query timeout"
                    : "RapidsSE did not answer within the network timeout")
                    + "; the connection was closed (wireline protocol 5 cannot cancel a statement)", "HYT00", e);
        return new SQLNonTransientConnectionException("connection to RapidsSE at " + host + ":" + port + " lost: " + e.getMessage(), "08S01", e);
    }

    // ------------------------------------------------------------------------------ query dialog

    /**
     * One Query Dialog: QueryExecuteRequest, then per statement either an ErrorResponse, or a
     * StatementResponse, or a RowMetadataResponse with RowDataResponses and a StatementResponse;
     * a QueryExecuteResponse ends it. An ErrorResponse before the QueryReceiptResponse (a syntax
     * error) ends the dialog at once.
     */
    final class QueryRun {
        final SeStatement owner;
        // what has been read off the socket
        private boolean receipt, wireDone;
        private int columns;
        /** not null: the rest of the dialog was read ahead, to free the connection for another statement */
        private java.util.ArrayDeque<Object> buffer;
        // what the statement has consumed
        private boolean finished, inResultSet;
        private final int timeoutMillis;
        Msg.StatementDone lastDone;

        QueryRun(SeStatement owner, int timeoutMillis) {
            this.owner = owner;
            this.timeoutMillis = timeoutMillis;
        }

        boolean finished() {
            return finished;
        }

        private void end() {
            finished = true;
            inResultSet = false;
            if (active == this) active = null;
        }

        /** @return a List of columns (a result set starts), a StatementDone (an update count), or null: the dialog ended */
        Object next() throws SQLException {
            synchronized (SeConnection.this) {
                if (inResultSet) skipRows();
                if (finished) return null;
                return read();
            }
        }

        /** @return the next rows of the current result set, or null at its end */
        List<Object[]> rows() throws SQLException {
            synchronized (SeConnection.this) {
                if (!inResultSet || finished) return null;
                Object o = read();
                if (o instanceof RowBlock) return ((RowBlock) o).rows;
                return null;
            }
        }

        private void skipRows() {
            try {
                while (inResultSet && !finished) read();
            } catch (SQLException ignored) {
                // an error while the rest of a result set nobody reads is skipped
            }
        }

        /** Runs the dialog to its end, dropping what is left of it. */
        void drain() {
            synchronized (SeConnection.this) {
                if (buffer != null) buffer.clear();
                while (!wireDone && !closed) {
                    try {
                        wire();
                    } catch (SQLException e) {
                        break;                  // the connection broke
                    }
                }
                end();
            }
        }

        /**
         * Reads the rest of the dialog into memory, so that another statement can use the
         * connection while the results of this one are still being read.
         */
        void detach() throws SQLException {
            synchronized (SeConnection.this) {
                if (buffer == null) buffer = new java.util.ArrayDeque<>();
                while (!wireDone) buffer.add(wire());
                if (active == this) active = null;
            }
        }

        /** The next event of the dialog, in the order the server sent them. */
        private Object read() throws SQLException {
            Object e;
            if (buffer != null && !buffer.isEmpty()) e = buffer.poll();
            else if (wireDone) e = END;
            else e = wire();
            if (e instanceof Failure) {
                inResultSet = false;
                if (((Failure) e).endsDialog) end();
                throw error(((Failure) e).error);
            }
            if (e instanceof List) {
                inResultSet = true;
                return e;
            }
            if (e instanceof RowBlock) return e;
            if (e instanceof Msg.StatementDone) {
                lastDone = (Msg.StatementDone) e;
                if (inResultSet) { inResultSet = false; return null; }      // the end of the rows
                return e;
            }
            end();
            return null;
        }

        /** Reads messages off the socket up to the next event. */
        private Object wire() throws SQLException {
            try {
                while (true) {
                    int t = ch.read();
                    CompactReader r = ch.reader();
                    switch (t) {
                        case Msg.WARNING_RESPONSE: {
                            SQLWarning w = warning(Msg.error(r));
                            if (owner != null) owner.addWarning(w); else addWarning(w);
                            break;
                        }
                        case Msg.QUERY_RECEIPT_RESPONSE:
                            receipt = true;
                            break;
                        case Msg.ERROR_RESPONSE: {
                            Msg.ServerError e = Msg.error(r);
                            if (!receipt) wireDone = true;        // nothing was executed: the dialog is over
                            return new Failure(e, !receipt);
                        }
                        case Msg.ROW_METADATA_RESPONSE: {
                            List<Msg.Column> cols = Msg.rowMetadata(r);
                            columns = cols.size();
                            return cols;
                        }
                        case Msg.ROW_DATA_RESPONSE:
                            return new RowBlock(Msg.rows(r, columns));
                        case Msg.STATEMENT_RESPONSE:
                            return Msg.statementDone(r);
                        case Msg.QUERY_EXECUTE_RESPONSE:
                            wireDone = true;
                            return END;
                        case Msg.SHUTDOWN_NOTIFICATION:
                        case Msg.DISCONNECT_NOTIFICATION:
                            throw new IOException("the server is shutting down (" + Msg.typeName(t) + ")");
                        default:
                            throw new IOException("unexpected " + Msg.typeName(t) + " in a query dialog");
                    }
                }
            } catch (IOException e) {
                wireDone = true;
                finished = true;
                inResultSet = false;
                throw broken(e, timeoutMillis > 0);
            }
        }
    }

    private static final Object END = new Object();

    private static final class Failure {
        final Msg.ServerError error;
        final boolean endsDialog;

        Failure(Msg.ServerError error, boolean endsDialog) {
            this.error = error;
            this.endsDialog = endsDialog;
        }
    }

    private static final class RowBlock {
        final List<Object[]> rows;

        RowBlock(List<Object[]> rows) {
            this.rows = rows;
        }
    }

    /**
     * Starts a query dialog. The protocol runs one dialog at a time: when another statement of
     * this connection still has results to read, they are read into memory first.
     */
    synchronized QueryRun begin(SeStatement owner, String sql, long maxRows, int timeoutSeconds) throws SQLException {
        checkOpen();
        if (active != null) {
            active.detach();
            checkOpen();
        }
        String q = terminated(sql);
        int timeoutMillis = timeoutSeconds > 0 ? (int) Math.min(Integer.MAX_VALUE, timeoutSeconds * 1000L) : networkTimeoutMillis;
        QueryRun run = new QueryRun(owner, timeoutSeconds > 0 ? timeoutMillis : 0);
        try {
            ch.setReadTimeout(timeoutMillis);
            CompactWriter w = ch.message();
            w.string(1, q);
            if (cfg.continueBatchOnError) w.bool(2, true);
            if (cfg.rowsPerRowDataResponse != 10000) w.i32(3, cfg.rowsPerRowDataResponse);
            long limit = cfg.maxRowsToReturn;
            if (maxRows > 0 && (limit < 0 || maxRows < limit)) limit = maxRows;
            if (limit >= 0) w.i64(5, limit);
            ch.send(Msg.QUERY_EXECUTE_REQUEST, w);
        } catch (IOException e) {
            throw broken(e, false);
        }
        active = run;
        dirty = true;
        if (startsWithWord(q, "create") || startsWithWord(q, "drop")) tableColumns.clear();
        return run;
    }

    /** RapidsSE wants every statement ended by a semicolon. */
    static String terminated(String sql) throws SQLException {
        if (sql == null) throw new SQLException("the SQL text is null", "42000");
        int e = sql.length();
        while (e > 0 && Character.isWhitespace(sql.charAt(e - 1))) e--;
        if (e == 0) throw new SQLException("the SQL text is empty", "42000");
        return sql.charAt(e - 1) == ';' ? sql : sql.substring(0, e) + ";";
    }

    static boolean startsWithWord(String sql, String word) {
        int i = 0, n = sql.length();
        while (i < n && Character.isWhitespace(sql.charAt(i))) i++;
        return sql.regionMatches(true, i, word, 0, word.length())
                && (i + word.length() == n || !Character.isLetterOrDigit(sql.charAt(i + word.length())));
    }

    /** Runs one statement that returns no rows; @return the rows it affected. */
    long update(String sql) throws SQLException {
        synchronized (this) {
            QueryRun run = begin(null, sql, -1, 0);
            long n = 0;
            SQLException failure = null;
            try {
                Object o = run.next();
                if (o instanceof Msg.StatementDone) n = ((Msg.StatementDone) o).affectedRows;
            } catch (SQLException e) {
                failure = e;
            }
            run.drain();
            if (failure != null) throw failure;
            return n;
        }
    }

    /** The columns of a table in table order, from the system table `columns`. */
    List<Col> columnsOf(String table) throws SQLException {
        String name = table.substring(table.lastIndexOf('.') + 1).replace("`", "");
        synchronized (this) {
            List<Col> cached = tableColumns.get(name.toLowerCase(java.util.Locale.ROOT));
            if (cached != null) return cached;
            java.util.TreeMap<Long, Col> byNumber = new java.util.TreeMap<>();
            for (Object[] r : systemTable("columns", "TableName", "ColumnNumber", "Name", "Type", "Scale", "Length", "Nullable"))
                if (r[0] != null && name.equalsIgnoreCase(r[0].toString()) && r[1] instanceof Long)
                    byNumber.put((Long) r[1], new Col(String.valueOf(r[2]), String.valueOf(r[3]).toUpperCase(java.util.Locale.ROOT),
                            r[4] instanceof Long ? ((Long) r[4]).intValue() : 0, r[5] instanceof Long ? ((Long) r[5]).intValue() : 0,
                            !Boolean.FALSE.equals(r[6])));
            if (byNumber.isEmpty()) throw new SQLException("Table does not exist: '" + table + "'", "42S02");
            List<Col> cols = new ArrayList<>(byNumber.values());
            tableColumns.put(name.toLowerCase(java.util.Locale.ROOT), cols);
            return cols;
        }
    }

    /**
     * The wanted columns of every row of a system table, each row once. The table is read with
     * SELECT * and the columns are found by name: RapidsSE 1.2.0 returns the first columns of a
     * system table, whatever the select list names, when the query has no WHERE; and it returns
     * each row once per partition of the node.
     */
    List<Object[]> systemTable(String table, String... wanted) throws SQLException {
        synchronized (this) {
            boolean wasDirty = dirty;
            QueryRun run = begin(null, "select * from " + table + ";", -1, 0);
            dirty = wasDirty;
            List<Object[]> out = new ArrayList<>();
            java.util.Set<List<Object>> seen = new java.util.HashSet<>();
            SQLException failure = null;
            try {
                Object o = run.next();
                if (o instanceof List) {
                    @SuppressWarnings("unchecked") List<Msg.Column> cols = (List<Msg.Column>) o;
                    int[] at = new int[wanted.length];
                    for (int w = 0; w < wanted.length; w++) {
                        at[w] = -1;
                        for (int c = 0; c < cols.size(); c++) {
                            String n = cols.get(c).name;
                            // tableIndexes names its columns szCatalogName, szTableName, ...
                            if (n.equalsIgnoreCase(wanted[w]) || n.equalsIgnoreCase("sz" + wanted[w])) { at[w] = c; break; }
                        }
                        if (at[w] < 0) throw new SQLException("the system table " + table + " of this RapidsSE has no column " + wanted[w], "42S22");
                    }
                    for (List<Object[]> b; (b = run.rows()) != null; ) {
                        for (Object[] r : b) {
                            Object[] v = new Object[wanted.length];
                            for (int w = 0; w < wanted.length; w++) v[w] = at[w] < r.length ? r[at[w]] : null;
                            if (seen.add(java.util.Arrays.asList(v))) out.add(v);
                        }
                    }
                }
            } catch (SQLException e) {
                failure = e;
            }
            run.drain();
            if (failure != null) throw failure;
            return out;
        }
    }

    /** Runs a query on behalf of the driver itself and returns all its rows. */
    List<Object[]> internalQuery(String sql) throws SQLException {
        synchronized (this) {
            boolean wasDirty = dirty;
            QueryRun run = begin(null, sql, -1, 0);
            dirty = wasDirty;
            List<Object[]> all = new ArrayList<>();
            SQLException failure = null;
            try {
                Object o = run.next();
                if (o instanceof List) {
                    for (List<Object[]> b; (b = run.rows()) != null; ) all.addAll(b);
                }
            } catch (SQLException e) {
                failure = e;
            }
            run.drain();
            if (failure != null) throw failure;
            return all;
        }
    }

    // ------------------------------------------------------------------------------- Connection

    @Override public Statement createStatement() throws SQLException {
        return createStatement(ResultSet.TYPE_FORWARD_ONLY, ResultSet.CONCUR_READ_ONLY);
    }

    @Override public Statement createStatement(int type, int concurrency) throws SQLException {
        checkOpen();
        checkResultSetKind(type, concurrency);
        return new SeStatement(this, type);
    }

    @Override public Statement createStatement(int type, int concurrency, int holdability) throws SQLException {
        return createStatement(type, concurrency);
    }

    @Override public PreparedStatement prepareStatement(String sql) throws SQLException {
        return prepareStatement(sql, ResultSet.TYPE_FORWARD_ONLY, ResultSet.CONCUR_READ_ONLY);
    }

    @Override public PreparedStatement prepareStatement(String sql, int type, int concurrency) throws SQLException {
        checkOpen();
        checkResultSetKind(type, concurrency);
        return new SePreparedStatement(this, sql, type);
    }

    @Override public PreparedStatement prepareStatement(String sql, int type, int concurrency, int holdability) throws SQLException {
        return prepareStatement(sql, type, concurrency);
    }

    @Override public PreparedStatement prepareStatement(String sql, int autoGeneratedKeys) throws SQLException {
        if (autoGeneratedKeys != Statement.NO_GENERATED_KEYS) throw unsupported("retrieval of auto-generated keys");
        return prepareStatement(sql);
    }

    /**
     * Result sets are read-only and move forward only. TYPE_SCROLL_INSENSITIVE is accepted as a
     * request (JMeter asks for it) and such a result set still only moves forward.
     */
    private static void checkResultSetKind(int type, int concurrency) throws SQLException {
        if (type == ResultSet.TYPE_SCROLL_SENSITIVE) throw unsupported("a result set sensitive to changes");
        if (concurrency != ResultSet.CONCUR_READ_ONLY) throw unsupported("an updatable result set");
    }

    @Override public String nativeSQL(String sql) throws SQLException {
        checkOpen();
        return sql;
    }

    /** RapidsSE has no transactions: every statement takes effect at once. */
    @Override public void setAutoCommit(boolean on) throws SQLException {
        checkOpen();
        if (!on && autoCommit)
            addWarning(new SQLWarning("RapidsSE has no transactions: statements take effect at once and cannot be rolled back", "01000"));
        autoCommit = on;
        dirty = false;
    }

    @Override public boolean getAutoCommit() throws SQLException {
        checkOpen();
        return autoCommit;
    }

    @Override public void commit() throws SQLException {
        checkOpen();
        dirty = false;
    }

    @Override public void rollback() throws SQLException {
        checkOpen();
        if (dirty && !autoCommit) {
            dirty = false;
            throw new SQLException("cannot roll back: RapidsSE has no transactions and the statements run on this connection already took effect", "0A000");
        }
    }

    @Override public synchronized void close() {
        if (closed) return;
        closed = true;
        if (ch == null) return;
        try {
            if (active != null) {
                // do not wait for a running statement: closing the socket ends it for this client
            } else {
                ch.send(Msg.DISCONNECT_REQUEST, ch.message());
            }
        } catch (IOException ignored) {
            // closing anyway
        }
        active = null;
        ch.close();
    }

    @Override public boolean isClosed() {
        return closed;
    }

    @Override public DatabaseMetaData getMetaData() throws SQLException {
        checkOpen();
        return new SeDatabaseMetaData(this);
    }

    @Override public void setReadOnly(boolean ro) throws SQLException {
        checkOpen();
        readOnly = ro;      // a hint only
    }

    @Override public boolean isReadOnly() throws SQLException {
        checkOpen();
        return readOnly;
    }

    @Override public void setCatalog(String catalog) throws SQLException {
        checkOpen();        // RapidsSE has the one catalog
    }

    @Override public String getCatalog() throws SQLException {
        checkOpen();
        return SeDatabaseMetaData.CATALOG;
    }

    @Override public void setSchema(String schema) throws SQLException {
        checkOpen();
    }

    @Override public String getSchema() throws SQLException {
        checkOpen();
        return SeDatabaseMetaData.SCHEMA;
    }

    @Override public void setTransactionIsolation(int level) throws SQLException {
        checkOpen();
        if (level != TRANSACTION_NONE && level != TRANSACTION_READ_UNCOMMITTED && level != TRANSACTION_READ_COMMITTED)
            throw unsupported("transaction isolation level " + level);
    }

    @Override public int getTransactionIsolation() throws SQLException {
        checkOpen();
        return TRANSACTION_NONE;
    }

    @Override public synchronized SQLWarning getWarnings() throws SQLException {
        checkOpen();
        return warnings;
    }

    @Override public synchronized void clearWarnings() throws SQLException {
        checkOpen();
        warnings = null;
    }

    @Override public Map<String, Class<?>> getTypeMap() throws SQLException {
        checkOpen();
        return new HashMap<>();
    }

    @Override public void setHoldability(int holdability) throws SQLException {
        checkOpen();
        if (holdability != ResultSet.HOLD_CURSORS_OVER_COMMIT) throw unsupported("closing result sets at commit");
    }

    @Override public int getHoldability() throws SQLException {
        checkOpen();
        return ResultSet.HOLD_CURSORS_OVER_COMMIT;
    }

    /** A Ping Dialog. Results a statement of this connection has not read yet are read into memory first. */
    @Override public boolean isValid(int timeoutSeconds) throws SQLException {
        if (timeoutSeconds < 0) throw new SQLException("the timeout is negative", "HY000");
        synchronized (this) {
            if (closed) return false;
            try {
                if (active != null) active.detach();
            } catch (SQLException e) {
                return false;
            }
            if (closed) return false;
            try {
                int before = ch.getReadTimeout();
                ch.setReadTimeout(timeoutSeconds * 1000);
                ch.send(Msg.PING_REQUEST, ch.message());
                int t;
                do { t = ch.read(); } while (t == Msg.WARNING_RESPONSE);
                ch.setReadTimeout(before);
                if (t == Msg.PING_RESPONSE) return true;
                throw new IOException("answered a ping with " + Msg.typeName(t));
            } catch (IOException e) {
                closed = true;
                ch.close();
                return false;
            }
        }
    }

    @Override public void setClientInfo(String name, String value) throws SQLClientInfoException {
        if (value == null) clientInfo.remove(name); else clientInfo.setProperty(name, value);
    }

    @Override public void setClientInfo(Properties p) throws SQLClientInfoException {
        clientInfo.clear();
        if (p != null) clientInfo.putAll(p);
    }

    @Override public String getClientInfo(String name) throws SQLException {
        checkOpen();
        return clientInfo.getProperty(name);
    }

    @Override public Properties getClientInfo() throws SQLException {
        checkOpen();
        Properties p = new Properties();
        p.putAll(clientInfo);
        return p;
    }

    @Override public void abort(Executor executor) {
        closed = true;
        active = null;
        if (ch != null) ch.close();
    }

    /** Applies to every later read from the server; a read that times out closes the connection. */
    @Override public synchronized void setNetworkTimeout(Executor executor, int millis) throws SQLException {
        checkOpen();
        if (millis < 0) throw new SQLException("the timeout is negative", "HY000");
        networkTimeoutMillis = millis;
        try {
            if (active == null) ch.setReadTimeout(millis);
        } catch (IOException e) {
            throw broken(e, false);
        }
    }

    @Override public int getNetworkTimeout() throws SQLException {
        checkOpen();
        return networkTimeoutMillis;
    }
}

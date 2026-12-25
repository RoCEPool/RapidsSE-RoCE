package io.rocepool.rapidsse.jdbc;

import java.io.IOException;
import java.io.InputStream;
import java.io.Reader;
import java.math.BigDecimal;
import java.nio.charset.StandardCharsets;
import java.sql.Date;
import java.sql.ParameterMetaData;
import java.sql.ResultSet;
import java.sql.ResultSetMetaData;
import java.sql.SQLException;
import java.sql.Time;
import java.sql.Timestamp;
import java.sql.Types;
import java.time.LocalDateTime;
import java.util.ArrayList;
import java.util.Calendar;
import java.util.List;

/**
 * A prepared statement. The parameter values are put into the statement text as SQL literals
 * when it is executed (RapidsSE does not implement server-side prepared statements).
 */
final class SePreparedStatement extends BasePreparedStatement {
    private static final Object UNSET = new Object();

    private final String sql;
    private final List<String> parts;
    private final Spool.Insert insert;        // not null: an INSERT ... VALUES, run as a LOAD
    private final Object[] params;
    private final List<Object[]> batch = new ArrayList<>();

    SePreparedStatement(SeConnection conn, String sql, int resultSetType) throws SQLException {
        super(conn, resultSetType);
        if (sql == null) throw new SQLException("the SQL text is null", "42000");
        this.sql = sql;
        this.parts = Literal.split(sql);
        this.params = new Object[parts.size() - 1];
        java.util.Arrays.fill(params, UNSET);
        this.insert = Spool.parse(sql);
    }

    private void set(int index, Object value) throws SQLException {
        checkOpen();
        if (index < 1 || index > params.length)
            throw new SQLException("parameter index " + index + " is outside 1.." + params.length, "07009");
        params[index - 1] = Literal.normalise(value);
    }

    private Object[] bound() throws SQLException {
        for (int i = 0; i < params.length; i++)
            if (params[i] == UNSET) throw new SQLException("no value was set for parameter " + (i + 1), "07001");
        return params.clone();
    }

    private String render(Object[] values) throws SQLException {
        StringBuilder s = new StringBuilder(sql.length() + 16 * values.length);
        for (int i = 0; i < values.length; i++)
            s.append(parts.get(i)).append(Literal.sql(values[i], conn.cfg.unsafeStringLiterals));
        return s.append(parts.get(values.length)).toString();
    }

    // -------------------------------------------------------------------------------- execution

    @Override public boolean execute() throws SQLException {
        checkOpen();
        Object[] v = bound();
        if (insert != null) {
            List<Object[]> one = new ArrayList<>();
            one.add(v);
            setUpdateCount(Spool.run(conn, insert, one));
            return false;
        }
        return run(render(v));
    }

    @Override public ResultSet executeQuery() throws SQLException {
        if (!execute()) throw new SQLException("the statement did not return a result set", "02000");
        return currentResultSet();
    }

    @Override public int executeUpdate() throws SQLException {
        return (int) Math.min(Integer.MAX_VALUE, executeLargeUpdate());
    }

    @Override public long executeLargeUpdate() throws SQLException {
        if (execute()) throw new SQLException("the statement returned a result set: use executeQuery() or execute()", "0100E");
        return Math.max(0, getLargeUpdateCount());
    }

    @Override public void addBatch() throws SQLException {
        checkOpen();
        batch.add(bound());
    }

    @Override public void clearBatch() throws SQLException {
        checkOpen();
        batch.clear();
    }

    /** An INSERT batch is one LOAD of all its rows; any other batch is one batched query. */
    @Override public int[] executeBatch() throws SQLException {
        checkOpen();
        List<Object[]> rows = new ArrayList<>(batch);
        batch.clear();
        if (rows.isEmpty()) return new int[0];
        if (insert != null) {
            long loaded = Spool.run(conn, insert, rows);
            setUpdateCount(loaded);
            int[] counts = new int[rows.size()];
            java.util.Arrays.fill(counts, loaded == (long) rows.size() * insert.rowsPerExecution() ? insert.rowsPerExecution() : SUCCESS_NO_INFO);
            return counts;
        }
        List<String> sqls = new ArrayList<>(rows.size());
        for (Object[] r : rows) sqls.add(SeConnection.terminated(render(r)));
        return runBatch(sqls);
    }

    @Override public void addBatch(String sql) throws SQLException {
        throw new SQLException("addBatch(String) cannot be called on a prepared statement", "HY010");
    }

    @Override public void clearParameters() throws SQLException {
        checkOpen();
        java.util.Arrays.fill(params, UNSET);
    }

    /** Known once the statement has been executed. */
    @Override public ResultSetMetaData getMetaData() throws SQLException {
        checkOpen();
        ResultSet rs = currentResultSet();
        return rs == null ? null : rs.getMetaData();
    }

    @Override public ParameterMetaData getParameterMetaData() throws SQLException {
        checkOpen();
        final int n = params.length;
        return new ParameterMetaData() {
            private void check(int p) throws SQLException {
                if (p < 1 || p > n) throw new SQLException("parameter index " + p + " is outside 1.." + n, "07009");
            }
            @Override public int getParameterCount() { return n; }
            @Override public int isNullable(int p) throws SQLException { check(p); return parameterNullableUnknown; }
            @Override public boolean isSigned(int p) throws SQLException { check(p); return false; }
            @Override public int getPrecision(int p) throws SQLException { check(p); return 0; }
            @Override public int getScale(int p) throws SQLException { check(p); return 0; }
            @Override public int getParameterType(int p) throws SQLException { check(p); return Types.VARCHAR; }
            @Override public String getParameterTypeName(int p) throws SQLException { check(p); return "VARCHAR"; }
            @Override public String getParameterClassName(int p) throws SQLException { check(p); return "java.lang.Object"; }
            @Override public int getParameterMode(int p) throws SQLException { check(p); return parameterModeIn; }
            @Override public <T> T unwrap(Class<T> c) throws SQLException { if (c.isInstance(this)) return c.cast(this); throw new SQLException("not a wrapper for " + c); }
            @Override public boolean isWrapperFor(Class<?> c) { return c.isInstance(this); }
        };
    }

    // ------------------------------------------------------------------------------- parameters

    @Override public void setNull(int i, int sqlType) throws SQLException { set(i, null); }
    @Override public void setNull(int i, int sqlType, String typeName) throws SQLException { set(i, null); }
    @Override public void setBoolean(int i, boolean x) throws SQLException { set(i, x); }
    @Override public void setByte(int i, byte x) throws SQLException { set(i, x); }
    @Override public void setShort(int i, short x) throws SQLException { set(i, x); }
    @Override public void setInt(int i, int x) throws SQLException { set(i, x); }
    @Override public void setLong(int i, long x) throws SQLException { set(i, x); }
    @Override public void setFloat(int i, float x) throws SQLException { set(i, x); }
    @Override public void setDouble(int i, double x) throws SQLException { set(i, x); }
    @Override public void setBigDecimal(int i, BigDecimal x) throws SQLException { set(i, x); }
    @Override public void setString(int i, String x) throws SQLException { set(i, x); }
    @Override public void setNString(int i, String x) throws SQLException { set(i, x); }
    @Override public void setDate(int i, Date x) throws SQLException { set(i, x); }
    @Override public void setTime(int i, Time x) throws SQLException { set(i, x); }
    @Override public void setTimestamp(int i, Timestamp x) throws SQLException { set(i, x); }
    @Override public void setObject(int i, Object x) throws SQLException { set(i, x); }

    /** The calendar gives the time zone the value is to be written in. */
    @Override public void setTimestamp(int i, Timestamp x, Calendar cal) throws SQLException {
        if (x == null || cal == null) { set(i, x); return; }
        set(i, LocalDateTime.ofInstant(x.toInstant(), cal.getTimeZone().toZoneId()));
    }

    @Override public void setDate(int i, Date x, Calendar cal) throws SQLException {
        if (x == null || cal == null) { set(i, x); return; }
        set(i, java.time.Instant.ofEpochMilli(x.getTime()).atZone(cal.getTimeZone().toZoneId()).toLocalDate());
    }

    @Override public void setTime(int i, Time x, Calendar cal) throws SQLException {
        if (x == null || cal == null) { set(i, x); return; }
        set(i, java.time.Instant.ofEpochMilli(x.getTime()).atZone(cal.getTimeZone().toZoneId()).toLocalTime());
    }

    @Override public void setObject(int i, Object x, int targetSqlType) throws SQLException {
        setObject(i, x, targetSqlType, -1);
    }

    @Override public void setObject(int i, Object x, int targetSqlType, int scale) throws SQLException {
        if (x == null) { set(i, null); return; }
        try {
            switch (targetSqlType) {
                case Types.CHAR: case Types.VARCHAR: case Types.LONGVARCHAR: case Types.NCHAR: case Types.NVARCHAR: case Types.LONGNVARCHAR: case Types.CLOB:
                    set(i, x instanceof String ? x : SeResultSet.text(Literal.normalise(x)));
                    return;
                case Types.TINYINT: case Types.SMALLINT: case Types.INTEGER: case Types.BIGINT:
                    if (x instanceof String) { set(i, new BigDecimal(((String) x).trim()).longValueExact()); return; }
                    if (x instanceof Boolean) { set(i, (Boolean) x ? 1L : 0L); return; }
                    break;
                case Types.DECIMAL: case Types.NUMERIC: case Types.FLOAT: case Types.DOUBLE: case Types.REAL:
                    if (x instanceof String) x = new BigDecimal(((String) x).trim());
                    if (x instanceof BigDecimal && scale >= 0 && (targetSqlType == Types.DECIMAL || targetSqlType == Types.NUMERIC))
                        x = ((BigDecimal) x).setScale(scale, java.math.RoundingMode.HALF_UP);
                    break;
                case Types.BOOLEAN: case Types.BIT:
                    if (x instanceof Number) { set(i, ((Number) x).doubleValue() != 0); return; }
                    if (x instanceof String) { set(i, Boolean.parseBoolean(((String) x).trim()) || "1".equals(((String) x).trim())); return; }
                    break;
                case Types.DATE:
                    if (x instanceof String) x = java.time.LocalDate.parse(((String) x).trim());
                    else { Object v = Literal.normalise(x); x = v instanceof LocalDateTime ? ((LocalDateTime) v).toLocalDate() : v; }
                    break;
                case Types.TIMESTAMP: case Types.TIMESTAMP_WITH_TIMEZONE:
                    if (x instanceof String) x = LocalDateTime.parse(((String) x).trim().replace(' ', 'T'));
                    break;
                case Types.TIME:
                    if (x instanceof String) x = java.time.LocalTime.parse(((String) x).trim());
                    else { Object v = Literal.normalise(x); x = v instanceof LocalDateTime ? ((LocalDateTime) v).toLocalTime() : v; }
                    break;
                default:
            }
        } catch (RuntimeException e) {
            throw new SQLException("parameter " + i + ": cannot convert '" + x + "' to SQL type " + targetSqlType, "22018", e);
        }
        set(i, x);
    }

    @Override public void setCharacterStream(int i, Reader r) throws SQLException {
        set(i, r == null ? null : read(r, Long.MAX_VALUE));
    }

    @Override public void setCharacterStream(int i, Reader r, int length) throws SQLException {
        set(i, r == null ? null : read(r, length));
    }

    @Override public void setCharacterStream(int i, Reader r, long length) throws SQLException {
        set(i, r == null ? null : read(r, length));
    }

    @Override public void setClob(int i, Reader r) throws SQLException {
        setCharacterStream(i, r);
    }

    @Override public void setClob(int i, Reader r, long length) throws SQLException {
        setCharacterStream(i, r, length);
    }

    @Override public void setAsciiStream(int i, InputStream in) throws SQLException {
        set(i, in == null ? null : read(new java.io.InputStreamReader(in, StandardCharsets.US_ASCII), Long.MAX_VALUE));
    }

    @Override public void setAsciiStream(int i, InputStream in, int length) throws SQLException {
        set(i, in == null ? null : read(new java.io.InputStreamReader(in, StandardCharsets.US_ASCII), length));
    }

    @Override public void setAsciiStream(int i, InputStream in, long length) throws SQLException {
        set(i, in == null ? null : read(new java.io.InputStreamReader(in, StandardCharsets.US_ASCII), length));
    }

    private static String read(Reader r, long max) throws SQLException {
        try {
            StringBuilder s = new StringBuilder();
            char[] buf = new char[4096];
            while (s.length() < max) {
                int n = r.read(buf, 0, (int) Math.min(buf.length, max - s.length()));
                if (n < 0) break;
                s.append(buf, 0, n);
            }
            return s.toString();
        } catch (IOException e) {
            throw new SQLException("cannot read the parameter stream: " + e.getMessage(), "HY000", e);
        }
    }
}

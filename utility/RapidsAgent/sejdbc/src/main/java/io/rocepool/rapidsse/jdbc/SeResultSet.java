package io.rocepool.rapidsse.jdbc;

import io.rocepool.rapidsse.jdbc.wire.Msg;

import java.io.ByteArrayInputStream;
import java.io.InputStream;
import java.io.Reader;
import java.io.StringReader;
import java.math.BigDecimal;
import java.math.RoundingMode;
import java.nio.charset.StandardCharsets;
import java.sql.Date;
import java.sql.ResultSet;
import java.sql.ResultSetMetaData;
import java.sql.SQLException;
import java.sql.SQLWarning;
import java.sql.Statement;
import java.sql.Time;
import java.sql.Timestamp;
import java.time.LocalDate;
import java.time.LocalDateTime;
import java.time.LocalTime;
import java.time.ZoneId;
import java.util.Calendar;
import java.util.List;
import java.util.Map;

/**
 * A read-only result set that moves forward only. Rows of a query arrive in blocks (one
 * RowDataResponse each); the next block is read from the socket when the current one is used up,
 * so a large result is never held in memory as a whole.
 */
final class SeResultSet extends BaseResultSet {
    private final SeStatement statement;
    final List<Msg.Column> columns;
    private final SeConnection.QueryRun run;      // null: all the rows are in `block`
    private final int type;
    private List<Object[]> block;
    private int index = -1;
    private Object[] row;
    private long rowNumber;
    private boolean done, closed, wasNull;
    private int fetchSize;

    /** A result set streamed from a query dialog. */
    SeResultSet(SeStatement statement, List<Msg.Column> columns, SeConnection.QueryRun run, int type) {
        this.statement = statement;
        this.columns = columns;
        this.run = run;
        this.type = type;
    }

    /** A result set over rows the driver already has (metadata). */
    SeResultSet(List<Msg.Column> columns, List<Object[]> rows) {
        this.statement = null;
        this.columns = columns;
        this.run = null;
        this.type = ResultSet.TYPE_FORWARD_ONLY;
        this.block = rows;
    }

    private void checkOpen() throws SQLException {
        if (closed) throw new SQLException("the result set is closed", "HY010");
    }

    @Override public boolean next() throws SQLException {
        checkOpen();
        if (done) return false;
        while (block == null || index + 1 >= block.size()) {
            if (run == null) {
                if (block != null && index + 1 < block.size()) break;
                return end();
            }
            List<Object[]> b;
            try {
                b = run.rows();
            } catch (SQLException e) {
                end();
                throw e;
            }
            if (b == null) return end();
            block = b;
            index = -1;
        }
        row = block.get(++index);
        rowNumber++;
        return true;
    }

    private boolean end() {
        done = true;
        row = null;
        block = null;
        return false;
    }

    @Override public void close() {
        if (closed) return;
        closeQuietly();
        if (statement != null) statement.resultSetClosed(this);
    }

    void closeQuietly() {
        closed = true;
        row = null;
        block = null;
    }

    @Override public boolean isClosed() {
        return closed;
    }

    @Override public boolean wasNull() throws SQLException {
        checkOpen();
        return wasNull;
    }

    @Override public ResultSetMetaData getMetaData() throws SQLException {
        checkOpen();
        return new SeResultSetMetaData(columns);
    }

    /** Column labels are compared without regard to case; the first match wins. */
    @Override public int findColumn(String label) throws SQLException {
        checkOpen();
        for (int i = 0; i < columns.size(); i++) if (columns.get(i).name.equalsIgnoreCase(label)) return i + 1;
        throw new SQLException("no column named '" + label + "' in the result set", "42S22");
    }

    // ------------------------------------------------------------------------------ position

    @Override public boolean isBeforeFirst() throws SQLException {
        checkOpen();
        return rowNumber == 0 && !done;
    }

    @Override public boolean isAfterLast() throws SQLException {
        checkOpen();
        return done && rowNumber > 0;
    }

    @Override public boolean isFirst() throws SQLException {
        checkOpen();
        return row != null && rowNumber == 1;
    }

    @Override public int getRow() throws SQLException {
        checkOpen();
        return row == null ? 0 : (int) Math.min(Integer.MAX_VALUE, rowNumber);
    }

    @Override public int getType() throws SQLException {
        checkOpen();
        return type;
    }

    @Override public int getConcurrency() throws SQLException {
        checkOpen();
        return ResultSet.CONCUR_READ_ONLY;
    }

    @Override public int getHoldability() throws SQLException {
        checkOpen();
        return ResultSet.HOLD_CURSORS_OVER_COMMIT;
    }

    @Override public int getFetchDirection() throws SQLException {
        checkOpen();
        return ResultSet.FETCH_FORWARD;
    }

    @Override public void setFetchDirection(int direction) throws SQLException {
        checkOpen();
        if (direction != ResultSet.FETCH_FORWARD) throw unsupported("a fetch direction other than forward");
    }

    @Override public int getFetchSize() throws SQLException {
        checkOpen();
        return fetchSize;
    }

    @Override public void setFetchSize(int rows) throws SQLException {
        checkOpen();
        fetchSize = rows;
    }

    @Override public Statement getStatement() throws SQLException {
        checkOpen();
        return statement;
    }

    @Override public SQLWarning getWarnings() throws SQLException {
        checkOpen();
        return null;          // warnings of a query are on its statement
    }

    @Override public void clearWarnings() throws SQLException {
        checkOpen();
    }

    // -------------------------------------------------------------------------------- values

    private Object value(int col) throws SQLException {
        checkOpen();
        if (row == null) throw new SQLException("the result set is not on a row: call next() first", "24000");
        if (col < 1 || col > columns.size()) throw new SQLException("column index " + col + " is outside 1.." + columns.size(), "42S22");
        Object v = col <= row.length ? row[col - 1] : null;
        wasNull = v == null;
        return v;
    }

    private SQLException cannot(int col, Object v, String target) {
        return new SQLException("column " + col + " (" + columns.get(col - 1).name + ", " + columns.get(col - 1).type
                + "): cannot convert " + (v instanceof String ? "'" + v + "'" : String.valueOf(v)) + " to " + target, "22018");
    }

    static String text(Object v) {
        if (v instanceof String) return (String) v;
        if (v instanceof BigDecimal) return ((BigDecimal) v).toPlainString();
        if (v instanceof LocalDateTime) return Literal.timestamp((LocalDateTime) v);
        if (v instanceof LocalTime) return Literal.time((LocalTime) v);
        if (v instanceof byte[]) return new String((byte[]) v, StandardCharsets.UTF_8);
        return String.valueOf(v);
    }

    @Override public String getString(int col) throws SQLException {
        Object v = value(col);
        return v == null ? null : text(v);
    }

    @Override public boolean getBoolean(int col) throws SQLException {
        Object v = value(col);
        if (v == null) return false;
        if (v instanceof Boolean) return (Boolean) v;
        if (v instanceof Long) return (Long) v != 0;
        if (v instanceof Double) return (Double) v != 0;
        if (v instanceof BigDecimal) return ((BigDecimal) v).signum() != 0;
        if (v instanceof String) {
            String s = ((String) v).trim();
            if (s.equalsIgnoreCase("true") || s.equals("1")) return true;
            if (s.equalsIgnoreCase("false") || s.equals("0")) return false;
        }
        throw cannot(col, v, "a boolean");
    }

    private BigDecimal decimal(int col, Object v, String target) throws SQLException {
        if (v instanceof BigDecimal) return (BigDecimal) v;
        if (v instanceof Long) return BigDecimal.valueOf((Long) v);
        if (v instanceof Double) {
            double d = (Double) v;
            if (Double.isNaN(d) || Double.isInfinite(d)) throw cannot(col, v, target);
            return BigDecimal.valueOf(d);
        }
        if (v instanceof Boolean) return (Boolean) v ? BigDecimal.ONE : BigDecimal.ZERO;
        if (v instanceof String) {
            try {
                return new BigDecimal(((String) v).trim());
            } catch (NumberFormatException e) {
                throw cannot(col, v, target);
            }
        }
        throw cannot(col, v, target);
    }

    private long integer(int col, long min, long max, String target) throws SQLException {
        Object v = value(col);
        if (v == null) return 0;
        long n;
        if (v instanceof Long) n = (Long) v;
        else if (v instanceof Boolean) n = (Boolean) v ? 1 : 0;
        else {
            BigDecimal d = decimal(col, v, target).setScale(0, RoundingMode.DOWN);     // towards zero, as a cast does
            if (d.compareTo(BigDecimal.valueOf(Long.MIN_VALUE)) < 0 || d.compareTo(BigDecimal.valueOf(Long.MAX_VALUE)) > 0)
                throw new SQLException("column " + col + ": " + text(v) + " is out of the range of " + target, "22003");
            n = d.longValue();
        }
        if (n < min || n > max) throw new SQLException("column " + col + ": " + n + " is out of the range of " + target, "22003");
        return n;
    }

    @Override public byte getByte(int col) throws SQLException {
        return (byte) integer(col, Byte.MIN_VALUE, Byte.MAX_VALUE, "a byte");
    }

    @Override public short getShort(int col) throws SQLException {
        return (short) integer(col, Short.MIN_VALUE, Short.MAX_VALUE, "a short");
    }

    @Override public int getInt(int col) throws SQLException {
        return (int) integer(col, Integer.MIN_VALUE, Integer.MAX_VALUE, "an int");
    }

    @Override public long getLong(int col) throws SQLException {
        return integer(col, Long.MIN_VALUE, Long.MAX_VALUE, "a long");
    }

    @Override public double getDouble(int col) throws SQLException {
        Object v = value(col);
        if (v == null) return 0;
        if (v instanceof Double) return (Double) v;
        if (v instanceof Long) return (Long) v;
        return decimal(col, v, "a double").doubleValue();
    }

    @Override public float getFloat(int col) throws SQLException {
        return (float) getDouble(col);
    }

    @Override public BigDecimal getBigDecimal(int col) throws SQLException {
        Object v = value(col);
        return v == null ? null : decimal(col, v, "a decimal");
    }

    @Deprecated @Override public BigDecimal getBigDecimal(int col, int scale) throws SQLException {
        BigDecimal d = getBigDecimal(col);
        return d == null ? null : d.setScale(scale, RoundingMode.HALF_UP);
    }

    @Override public byte[] getBytes(int col) throws SQLException {
        Object v = value(col);
        if (v == null) return null;
        if (v instanceof byte[]) return (byte[]) v;
        if (v instanceof String) return ((String) v).getBytes(StandardCharsets.UTF_8);
        throw cannot(col, v, "bytes");
    }

    private LocalDateTime dateTime(int col, Object v, String target) throws SQLException {
        if (v instanceof LocalDateTime) return (LocalDateTime) v;
        if (v instanceof LocalDate) return ((LocalDate) v).atStartOfDay();
        if (v instanceof LocalTime) return ((LocalTime) v).atDate(LocalDate.of(1970, 1, 1));
        if (v instanceof String) {
            String s = ((String) v).trim();
            try {
                if (s.length() <= 10 && s.indexOf(':') < 0) return LocalDate.parse(s).atStartOfDay();
                if (s.indexOf('-') < 0) return LocalTime.parse(s).atDate(LocalDate.of(1970, 1, 1));
                return LocalDateTime.parse(s.replace(' ', 'T'));
            } catch (RuntimeException e) {
                throw cannot(col, v, target);
            }
        }
        throw cannot(col, v, target);
    }

    @Override public Timestamp getTimestamp(int col) throws SQLException {
        Object v = value(col);
        return v == null ? null : Timestamp.valueOf(dateTime(col, v, "a timestamp"));
    }

    @Override public Timestamp getTimestamp(int col, Calendar cal) throws SQLException {
        Object v = value(col);
        if (v == null) return null;
        LocalDateTime t = dateTime(col, v, "a timestamp");
        if (cal == null) return Timestamp.valueOf(t);
        return Timestamp.from(t.atZone(cal.getTimeZone().toZoneId()).toInstant());
    }

    @Override public Date getDate(int col) throws SQLException {
        Object v = value(col);
        if (v == null) return null;
        if (v instanceof LocalTime) throw cannot(col, v, "a date");
        return Date.valueOf(dateTime(col, v, "a date").toLocalDate());
    }

    @Override public Date getDate(int col, Calendar cal) throws SQLException {
        Object v = value(col);
        if (v == null) return null;
        if (v instanceof LocalTime) throw cannot(col, v, "a date");
        LocalDate d = dateTime(col, v, "a date").toLocalDate();
        if (cal == null) return Date.valueOf(d);
        return new Date(d.atStartOfDay(cal.getTimeZone().toZoneId()).toInstant().toEpochMilli());
    }

    @Override public Time getTime(int col) throws SQLException {
        Object v = value(col);
        if (v == null) return null;
        if (v instanceof LocalDate) throw cannot(col, v, "a time");
        return Time.valueOf(dateTime(col, v, "a time").toLocalTime().withNano(0));
    }

    @Override public Time getTime(int col, Calendar cal) throws SQLException {
        Object v = value(col);
        if (v == null) return null;
        if (v instanceof LocalDate) throw cannot(col, v, "a time");
        LocalTime t = dateTime(col, v, "a time").toLocalTime();
        if (cal == null) return Time.valueOf(t.withNano(0));
        ZoneId z = cal.getTimeZone().toZoneId();
        return new Time(t.atDate(LocalDate.of(1970, 1, 1)).atZone(z).toInstant().toEpochMilli());
    }

    /** The Java value by the column's declared type: see SeResultSetMetaData.getColumnClassName. */
    @Override public Object getObject(int col) throws SQLException {
        Object v = value(col);
        if (v == null) return null;
        Msg.DataType t = columns.get(col - 1).type;
        try {
            switch (t) {
                case BOOLEAN: return getBoolean(col);
                case TINYINT: case SMALLINT: case INTEGER: return v instanceof Long && fitsInt((Long) v) ? (Object) ((Long) v).intValue() : (Object) getLong(col);
                case BIGINT: return getLong(col);
                case DECIMAL: return getBigDecimal(col);
                case FLOAT: return getDouble(col);
                case DATE: return getDate(col);
                case TIME: return getTime(col);
                case TIMESTAMP: return getTimestamp(col);
                case VARBINARY: return getBytes(col);
                default: return text(v);       // VARCHAR, intervals
            }
        } catch (SQLException e) {
            wasNull = false;
            return v instanceof Msg.Interval ? v.toString() : v;       // a value that is not of the declared type: as it came
        }
    }

    private static boolean fitsInt(long n) {
        return n >= Integer.MIN_VALUE && n <= Integer.MAX_VALUE;
    }

    @Override public Object getObject(int col, Map<String, Class<?>> map) throws SQLException {
        return getObject(col);
    }

    @Override public <T> T getObject(int col, Class<T> c) throws SQLException {
        if (c == null) throw new SQLException("the class is null", "HY000");
        Object v = value(col);
        if (v == null) return null;
        Object r;
        if (c == String.class) r = text(v);
        else if (c == Long.class) r = getLong(col);
        else if (c == Integer.class) r = getInt(col);
        else if (c == Short.class) r = getShort(col);
        else if (c == Byte.class) r = getByte(col);
        else if (c == Double.class) r = getDouble(col);
        else if (c == Float.class) r = getFloat(col);
        else if (c == BigDecimal.class) r = getBigDecimal(col);
        else if (c == java.math.BigInteger.class) r = getBigDecimal(col).toBigInteger();
        else if (c == Boolean.class) r = getBoolean(col);
        else if (c == Timestamp.class) r = getTimestamp(col);
        else if (c == Date.class) r = getDate(col);
        else if (c == Time.class) r = getTime(col);
        else if (c == LocalDateTime.class) r = dateTime(col, v, "a timestamp");
        else if (c == LocalDate.class) r = dateTime(col, v, "a date").toLocalDate();
        else if (c == LocalTime.class) r = dateTime(col, v, "a time").toLocalTime();
        else if (c == byte[].class) r = getBytes(col);
        else if (c == Object.class) r = getObject(col);
        else throw unsupported("conversion to " + c.getName());
        return c.cast(r);
    }

    @Override public InputStream getAsciiStream(int col) throws SQLException {
        String s = getString(col);
        return s == null ? null : new ByteArrayInputStream(s.getBytes(StandardCharsets.US_ASCII));
    }

    @Override public InputStream getBinaryStream(int col) throws SQLException {
        byte[] b = getBytes(col);
        return b == null ? null : new ByteArrayInputStream(b);
    }

    @Override public Reader getCharacterStream(int col) throws SQLException {
        String s = getString(col);
        return s == null ? null : new StringReader(s);
    }
}

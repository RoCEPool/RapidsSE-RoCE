package io.rocepool.rapidsse.jdbc;

import java.math.BigDecimal;
import java.math.BigInteger;
import java.sql.SQLException;
import java.time.Instant;
import java.time.LocalDate;
import java.time.LocalDateTime;
import java.time.LocalTime;
import java.time.OffsetDateTime;
import java.time.ZoneId;
import java.time.ZonedDateTime;
import java.util.ArrayList;
import java.util.List;

/**
 * Parameter values as SQL literals. RapidsSE does not implement the prepared-statement messages
 * of the wireline protocol, so the driver puts the values into the statement text itself.
 */
final class Literal {
    private Literal() { }

    static String timestamp(LocalDateTime t) {
        StringBuilder s = new StringBuilder(26);
        s.append(String.format("%04d-%02d-%02d %02d:%02d:%02d", t.getYear(), t.getMonthValue(), t.getDayOfMonth(),
                t.getHour(), t.getMinute(), t.getSecond()));
        int micros = t.getNano() / 1000;           // RapidsSE keeps microseconds
        if (micros != 0) s.append('.').append(String.format("%06d", micros));
        return s.toString();
    }

    static String time(LocalTime t) {
        String s = String.format("%02d:%02d:%02d", t.getHour(), t.getMinute(), t.getSecond());
        int micros = t.getNano() / 1000;
        return micros == 0 ? s : s + "." + String.format("%06d", micros);
    }

    /** A value in the form the driver keeps it: java.time for dates and times. */
    static Object normalise(Object v) throws SQLException {
        if (v == null || v instanceof String || v instanceof Boolean || v instanceof BigDecimal
                || v instanceof LocalDate || v instanceof LocalDateTime || v instanceof LocalTime) return v;
        if (v instanceof Byte || v instanceof Short || v instanceof Integer || v instanceof Long) return ((Number) v).longValue();
        if (v instanceof BigInteger) return new BigDecimal((BigInteger) v);
        if (v instanceof Float || v instanceof Double) {
            double d = v instanceof Float ? Double.parseDouble(v.toString()) : (Double) v;    // 0.1f is 0.1, not 0.100000001490116
            if (Double.isNaN(d) || Double.isInfinite(d)) throw new SQLException("RapidsSE has no literal for " + d, "22003");
            return d;
        }
        if (v instanceof java.sql.Timestamp) return ((java.sql.Timestamp) v).toLocalDateTime();
        if (v instanceof java.sql.Date) return ((java.sql.Date) v).toLocalDate();
        if (v instanceof java.sql.Time) return ((java.sql.Time) v).toLocalTime();
        if (v instanceof java.util.Date) return LocalDateTime.ofInstant(((java.util.Date) v).toInstant(), ZoneId.systemDefault());
        if (v instanceof Instant) return LocalDateTime.ofInstant((Instant) v, ZoneId.systemDefault());
        if (v instanceof OffsetDateTime) return ((OffsetDateTime) v).atZoneSameInstant(ZoneId.systemDefault()).toLocalDateTime();
        if (v instanceof ZonedDateTime) return ((ZonedDateTime) v).withZoneSameInstant(ZoneId.systemDefault()).toLocalDateTime();
        if (v instanceof Character || v instanceof Enum || v instanceof java.util.UUID || v instanceof CharSequence) return v.toString();
        if (v instanceof byte[]) throw BaseStatement.unsupported("a binary parameter (RapidsSE has no binary columns)");
        throw new SQLException("RapidsSE JDBC driver: no SQL literal for a parameter of " + v.getClass().getName(), "HY004");
    }

    /** The SQL literal of a normalised value. */
    static String sql(Object v, boolean unsafeStrings) throws SQLException {
        if (v == null) return "NULL";
        if (v instanceof String) return string((String) v, unsafeStrings);
        if (v instanceof Boolean) return (Boolean) v ? "TRUE" : "FALSE";
        if (v instanceof Long) return v.toString();
        if (v instanceof BigDecimal) return ((BigDecimal) v).toPlainString();
        // a float literal has an exponent: RapidsSE rejects some decimal literals (0.0) against a FLOAT column
        if (v instanceof Double) return BigDecimal.valueOf((Double) v).toPlainString() + "e0";
        if (v instanceof LocalDate) return "DATE '" + v + "'";
        if (v instanceof LocalDateTime) return "TIMESTAMP '" + timestamp((LocalDateTime) v) + "'";
        if (v instanceof LocalTime) return "TIME '" + time((LocalTime) v) + "'";
        throw new SQLException("RapidsSE JDBC driver: no SQL literal for " + v.getClass().getName(), "HY004");
    }

    /**
     * RapidsSE 1.2.0 cannot take two characters inside a string literal: a doubled single quote
     * ('it''s') ends the server process with an assertion, and backslashes are dropped from the
     * value. Such a parameter is refused here unless unsafestringliterals=true.
     */
    static String string(String s, boolean unsafe) throws SQLException {
        if (!unsafe) {
            int q = s.indexOf('\''), b = s.indexOf('\\');
            if (q >= 0 || b >= 0)
                throw new SQLException("RapidsSE JDBC driver: a string parameter contains a "
                        + (q >= 0 ? "single quote" : "backslash") + ", which RapidsSE cannot take in an SQL string literal ("
                        + (q >= 0 ? "it stops the server" : "the server drops it from the value")
                        + "). Set the property unsafestringliterals=true to send it anyway.", "22023");
        }
        return "'" + s.replace("'", "''") + "'";
    }

    /**
     * Splits statement text at its parameter markers. A '?' inside a quoted string, a quoted
     * identifier or a comment is not a marker.
     * @return the text pieces around the markers: one more than there are markers
     */
    static List<String> split(String sql) {
        List<String> parts = new ArrayList<>();
        StringBuilder cur = new StringBuilder();
        int n = sql.length();
        for (int i = 0; i < n; i++) {
            char c = sql.charAt(i);
            if (c == '\'' || c == '"' || c == '`') {
                int e = i + 1;
                while (e < n) {
                    if (sql.charAt(e) == c) {
                        if (c != '`' && e + 1 < n && sql.charAt(e + 1) == c) { e += 2; continue; }   // a doubled quote
                        break;
                    }
                    e++;
                }
                cur.append(sql, i, Math.min(n, e + 1));
                i = e;
            } else if (c == '-' && i + 1 < n && sql.charAt(i + 1) == '-') {
                int e = sql.indexOf('\n', i);
                if (e < 0) e = n - 1;
                cur.append(sql, i, e + 1);
                i = e;
            } else if (c == '/' && i + 1 < n && sql.charAt(i + 1) == '*') {
                int e = sql.indexOf("*/", i + 2);
                e = e < 0 ? n - 1 : e + 1;
                cur.append(sql, i, e + 1);
                i = e;
            } else if (c == '?') {
                parts.add(cur.toString());
                cur.setLength(0);
            } else cur.append(c);
        }
        parts.add(cur.toString());
        return parts;
    }
}

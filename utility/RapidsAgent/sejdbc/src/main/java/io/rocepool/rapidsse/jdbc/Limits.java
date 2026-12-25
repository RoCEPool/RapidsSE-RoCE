package io.rocepool.rapidsse.jdbc;

import java.math.BigDecimal;
import java.math.BigInteger;
import java.math.RoundingMode;
import java.nio.charset.StandardCharsets;
import java.sql.SQLDataException;
import java.sql.SQLException;
import java.time.LocalDate;
import java.time.LocalDateTime;
import java.time.LocalTime;

/**
 * What a RapidsSE column can hold, measured on RapidsSE 1.2.0-dev2. LOAD does not report a value
 * outside these limits: it drops the whole row, cuts a text at the column's byte length, reads a
 * year below 100 as 20xx, or stores NULL. So every value of an INSERT is checked here first and
 * refused with the row and column, before anything is sent.
 */
final class Limits {
    private Limits() { }

    static final long INTEGER_MAX = 9223372036854775806L, INTEGER_MIN = -9223372036854775806L;
    /** a DECIMAL keeps at most 16 digits in all, whatever precision the column declares */
    static final BigInteger DECIMAL_UNSCALED_MAX = BigInteger.TEN.pow(16).subtract(BigInteger.ONE);
    static final int YEAR_MIN = 1900, YEAR_MAX = 2155;
    /** C_VCH_SIZE_MAX in the engine: LOAD drops a row with a longer text, whatever length the column declares. */
    static final int TEXT_MAX_BYTES = 4000;

    private static SQLException bad(SeConnection.Col col, long row, String what, String state) {
        return new SQLDataException("row " + row + ", column " + col.name + " (" + col.type + "): " + what, state);
    }

    private static String shown(Object v) {
        String s = String.valueOf(v);
        return s.length() > 60 ? s.substring(0, 57) + "..." : s;
    }

    /** @return the value in the form LOAD stores unchanged; throws when the column cannot hold it */
    static Object fit(SeConnection.Col col, Object v, long row) throws SQLException {
        if (v == null || (v instanceof String && ((String) v).isEmpty())) {
            if (!col.nullable)
                throw bad(col, row, v == null ? "NULL in a NOT NULL column" : "an empty string is stored as NULL, and the column is NOT NULL", "23502");
            return null;
        }
        try {
            switch (col.type) {
                case "INTEGER": {
                    long n;
                    if (v instanceof Long) n = (Long) v;
                    else if (v instanceof Boolean) n = (Boolean) v ? 1 : 0;
                    else n = decimal(v).setScale(0, RoundingMode.UNNECESSARY).longValueExact();
                    if (n > INTEGER_MAX || n < INTEGER_MIN) throw bad(col, row, n + " is outside " + INTEGER_MIN + " to " + INTEGER_MAX, "22003");
                    return n;
                }
                case "DECIMAL": {
                    BigDecimal d = decimal(v).setScale(col.scale, RoundingMode.HALF_UP);
                    if (d.unscaledValue().abs().compareTo(DECIMAL_UNSCALED_MAX) > 0)
                        throw bad(col, row, shown(v) + " needs more than the 16 digits a RapidsSE DECIMAL keeps (scale " + col.scale + ")", "22003");
                    if (col.length > 0 && d.precision() > Math.max(col.length, col.scale + 1) && d.signum() != 0)
                        throw bad(col, row, shown(v) + " does not fit DECIMAL(" + col.length + "," + col.scale + ")", "22003");
                    return d;
                }
                case "FLOAT": {
                    double d = v instanceof Double ? (Double) v : decimal(v).doubleValue();
                    if (Double.isNaN(d) || Double.isInfinite(d)) throw bad(col, row, d + " cannot be stored", "22003");
                    if (d != 0 && Math.abs(d) < Double.MIN_NORMAL) throw bad(col, row, d + " is too close to zero to be stored", "22003");
                    return d;
                }
                case "BOOLEAN": {
                    if (v instanceof Boolean) return v;
                    String s = String.valueOf(v).trim();
                    if (s.equalsIgnoreCase("true") || s.equals("1")) return Boolean.TRUE;
                    if (s.equalsIgnoreCase("false") || s.equals("0")) return Boolean.FALSE;
                    throw bad(col, row, "'" + shown(v) + "' is not a boolean", "22018");
                }
                case "DATE": {
                    LocalDate d = v instanceof LocalDate ? (LocalDate) v : v instanceof LocalDateTime ? ((LocalDateTime) v).toLocalDate()
                            : LocalDate.parse(String.valueOf(v).trim());
                    if (d.getYear() < YEAR_MIN || d.getYear() > YEAR_MAX)
                        throw bad(col, row, d + " is outside the years " + YEAR_MIN + " to " + YEAR_MAX + " that RapidsSE stores", "22008");
                    return d;
                }
                case "TIMESTAMP": {
                    LocalDateTime t = v instanceof LocalDateTime ? (LocalDateTime) v : v instanceof LocalDate ? ((LocalDate) v).atStartOfDay()
                            : LocalDateTime.parse(String.valueOf(v).trim().replace(' ', 'T'));
                    if (t.getYear() < YEAR_MIN || t.getYear() > YEAR_MAX)
                        throw bad(col, row, Literal.timestamp(t) + " is outside the years " + YEAR_MIN + " to " + YEAR_MAX + " that RapidsSE stores", "22008");
                    return t;
                }
                case "TIME":
                    return v instanceof LocalTime ? v : v instanceof LocalDateTime ? ((LocalDateTime) v).toLocalTime()
                            : LocalTime.parse(String.valueOf(v).trim());
                case "VARCHAR":
                case "CHAR": {
                    String s = SeResultSet.text(v);
                    int bytes = s.getBytes(StandardCharsets.UTF_8).length;       // the column length counts bytes
                    if (col.length > 0 && bytes > col.length)
                        throw bad(col, row, "the text is " + bytes + " bytes in UTF-8 and the column holds " + col.length + ": '" + shown(s) + "'", "22001");
                    if (bytes > TEXT_MAX_BYTES)
                        throw bad(col, row, "the text is " + bytes + " bytes in UTF-8; RapidsSE stores at most " + TEXT_MAX_BYTES
                                + " in one value, whatever the column declares: '" + shown(s) + "'", "22001");
                    return s;
                }
                default:
                    return v;
            }
        } catch (ArithmeticException | NumberFormatException | java.time.DateTimeException e) {
            throw bad(col, row, "'" + shown(v) + "' is not a valid " + col.type + " value", "22018");
        }
    }

    private static BigDecimal decimal(Object v) {
        if (v instanceof BigDecimal) return (BigDecimal) v;
        if (v instanceof Long) return BigDecimal.valueOf((Long) v);
        if (v instanceof Double) return BigDecimal.valueOf((Double) v);
        if (v instanceof Boolean) return (Boolean) v ? BigDecimal.ONE : BigDecimal.ZERO;
        return new BigDecimal(String.valueOf(v).trim());
    }
}

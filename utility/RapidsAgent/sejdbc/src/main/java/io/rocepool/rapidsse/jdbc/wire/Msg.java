package io.rocepool.rapidsse.jdbc.wire;

import java.io.IOException;
import java.math.BigDecimal;
import java.time.LocalDate;
import java.time.LocalDateTime;
import java.time.LocalTime;
import java.util.ArrayList;
import java.util.List;

/** Wireline protocol v5: message type ids, the data types, and the decoded server messages. */
public final class Msg {
    private Msg() { }

    public static final int PROTOCOL_VERSION = 5;

    // message types (MessageTypes.thrift): odd = sent by the client, even = sent by the server
    public static final int PROTOCOL_COMPATIBLE_REQUEST = 1, PROTOCOL_COMPATIBLE_RESPONSE = 2,
            PROTOCOL_INCOMPATIBLE_RESPONSE = 4, ERROR_RESPONSE = 6, WARNING_RESPONSE = 8,
            SHUTDOWN_NOTIFICATION = 10, DISCONNECT_NOTIFICATION = 12, DISCONNECT_REQUEST = 13,
            PING_REQUEST = 15, PING_RESPONSE = 16, CLEAR_TEXT_TUNNEL_REQUEST = 21,
            TUNNEL_SUPPORTED_RESPONSE = 22, PLAIN_AUTHENTICATION_REQUEST = 31,
            AUTHENTICATION_OK_RESPONSE = 38, SESSION_CHANGE_REQUEST = 41, SESSION_CHANGE_RESPONSE = 42,
            QUERY_EXECUTE_REQUEST = 51, QUERY_RECEIPT_RESPONSE = 52, ROW_METADATA_RESPONSE = 54,
            ROW_DATA_RESPONSE = 56, STATEMENT_RESPONSE = 58, QUERY_EXECUTE_RESPONSE = 60;

    public static String typeName(int t) {
        switch (t) {
            case 1: return "ProtocolCompatibleRequest"; case 2: return "ProtocolCompatibleResponse";
            case 4: return "ProtocolIncompatibleResponse"; case 6: return "ErrorResponse";
            case 8: return "WarningResponse"; case 10: return "ShutdownNotification";
            case 12: return "DisconnectNotification"; case 13: return "DisconnectRequest";
            case 15: return "PingRequest"; case 16: return "PingResponse";
            case 21: return "ClearTextTunnelRequest"; case 22: return "TunnelSupportedResponse";
            case 31: return "PlainAuthenticationRequest"; case 38: return "AuthenticationOkResponse";
            case 41: return "SessionChangeRequest"; case 42: return "SessionChangeResponse";
            case 51: return "QueryExecuteRequest"; case 52: return "QueryReceiptResponse";
            case 54: return "RowMetadataResponse"; case 56: return "RowDataResponse";
            case 58: return "StatementResponse"; case 60: return "QueryExecuteResponse";
            default: return "message type " + t;
        }
    }

    /** ColumnMetadata.thrift, enum DataType (ordinal = wire value). */
    public enum DataType {
        NULL, BOOLEAN, TINYINT, SMALLINT, INTEGER, BIGINT, DECIMAL, FLOAT, DATE, TIME, TIMESTAMP,
        INTERVAL_YEAR, INTERVAL_MONTH, INTERVAL_YEAR_TO_MONTH, INTERVAL_DAY, INTERVAL_HOUR,
        INTERVAL_MINUTE, INTERVAL_SECOND, INTERVAL_DAY_TO_HOUR, INTERVAL_DAY_TO_MINUTE,
        INTERVAL_DAY_TO_SECOND, INTERVAL_HOUR_TO_MINUTE, INTERVAL_HOUR_TO_SECOND,
        INTERVAL_MINUTE_TO_SECOND, VARCHAR, VARBINARY;

        private static final DataType[] ALL = values();

        static DataType of(int i) {
            return i >= 0 && i < ALL.length ? ALL[i] : VARCHAR;
        }

        public boolean isInterval() {
            return ordinal() >= INTERVAL_YEAR.ordinal() && ordinal() <= INTERVAL_MINUTE_TO_SECOND.ordinal();
        }
    }

    public static final class Column {
        public String name = "";
        public DataType type = DataType.VARCHAR;
        public int precision, scale;
        public boolean hasPrecision, hasScale;
        public Boolean nullable;
        public boolean autoIncrement;

        public Column() { }

        public Column(String name, DataType type) {
            this.name = name;
            this.type = type;
        }
    }

    /** An SQL interval value as the server sent it. */
    public static final class Interval {
        public int type;
        public boolean negative;
        public long year, month, day, hour, minute, second, nanos;
        private static final String[] NAMES = {"YEAR", "MONTH", "YEAR TO MONTH", "DAY", "HOUR", "MINUTE", "SECOND",
                "DAY TO HOUR", "DAY TO MINUTE", "DAY TO SECOND", "HOUR TO MINUTE", "HOUR TO SECOND", "MINUTE TO SECOND"};

        @Override public String toString() {
            String s;
            switch (type) {
                case 0: s = "" + year; break;
                case 1: s = "" + month; break;
                case 2: s = year + "-" + month; break;
                case 3: s = "" + day; break;
                case 4: s = "" + hour; break;
                case 5: s = "" + minute; break;
                case 6: s = sec(); break;
                case 7: s = day + " " + hour; break;
                case 8: s = day + " " + hour + ":" + two(minute); break;
                case 9: s = day + " " + hour + ":" + two(minute) + ":" + sec2(); break;
                case 10: s = hour + ":" + two(minute); break;
                case 11: s = hour + ":" + two(minute) + ":" + sec2(); break;
                default: s = minute + ":" + sec2();
            }
            return "INTERVAL '" + (negative ? "-" : "") + s + "' " + (type >= 0 && type < NAMES.length ? NAMES[type] : "");
        }

        private static String two(long v) { return v < 10 ? "0" + v : "" + v; }
        private String frac() { return nanos == 0 ? "" : "." + String.format("%09d", nanos).replaceAll("0+$", ""); }
        private String sec() { return second + frac(); }
        private String sec2() { return two(second) + frac(); }
    }

    public static final class ServerError {
        public int code;
        public String sqlState;
        public String text = "";
    }

    public static final class StatementDone {
        public String statementId = "";
        public long matchedRows, affectedRows;
        /** AffectedVerb: 0 SELECTED, 1 INSERTED, 2 UPDATED, 3 DELETED, 4 NONE */
        public int verb = 4;
    }

    public static final class QueryDone {
        public long parsed, succeeded, failed;
        public double seconds = Double.NaN;
    }

    public static final class Compatible {
        public int version;
        public String serverVersion = "", buildInfo = "";
    }

    // ---------------------------------------------------------------------------------- decoding

    public static ServerError error(CompactReader r) throws IOException {
        ServerError e = new ServerError();
        for (int f; (f = r.nextField()) != 0; ) {
            switch (f) {
                case 1: e.code = r.i32(); break;
                case 2: e.sqlState = r.string(); break;
                case 3: e.text = r.string(); break;
                default: r.skipField();
            }
        }
        return e;
    }

    public static Compatible compatible(CompactReader r) throws IOException {
        Compatible c = new Compatible();
        for (int f; (f = r.nextField()) != 0; ) {
            switch (f) {
                case 1: c.version = r.i32(); break;
                case 2: c.serverVersion = r.string(); break;
                case 3: c.buildInfo = r.string(); break;
                default: r.skipField();
            }
        }
        return c;
    }

    /** ProtocolIncompatibleResponse: returns its error message with the versions the server takes. */
    public static String incompatible(CompactReader r) throws IOException {
        int min = 0, max = 0;
        String server = "", text = "";
        for (int f; (f = r.nextField()) != 0; ) {
            switch (f) {
                case 2: min = r.i32(); break;
                case 3: max = r.i32(); break;
                case 4: server = r.string(); break;
                case 6: text = r.string(); break;
                default: r.skipField();
            }
        }
        return text + " (this driver speaks wireline protocol " + PROTOCOL_VERSION + ", server " + server
                + " accepts " + min + " to " + max + ")";
    }

    public static int receiptCount(CompactReader r) throws IOException {
        int n = 0;
        for (int f; (f = r.nextField()) != 0; ) {
            if (f == 1) {
                n = r.listBegin();
                for (int i = 0; i < n; i++) r.skip(CompactWriter.T_STRUCT);
            } else r.skipField();
        }
        return n;
    }

    public static List<Column> rowMetadata(CompactReader r) throws IOException {
        List<Column> cols = new ArrayList<>();
        for (int f; (f = r.nextField()) != 0; ) {
            if (f == 2) {
                int n = r.listBegin();
                for (int i = 0; i < n; i++) {
                    Column c = new Column();
                    r.structBegin();
                    for (int g; (g = r.nextField()) != 0; ) {
                        switch (g) {
                            case 1: c.name = r.string(); break;
                            case 2: c.type = DataType.of(r.i32()); break;
                            case 3: c.precision = r.i32(); c.hasPrecision = true; break;
                            case 4: c.scale = r.i32(); c.hasScale = true; break;
                            case 5: c.nullable = r.bool(); break;
                            case 8: c.autoIncrement = r.bool(); break;
                            default: r.skipField();
                        }
                    }
                    r.structEnd();
                    cols.add(c);
                }
            } else r.skipField();
        }
        return cols;
    }

    public static StatementDone statementDone(CompactReader r) throws IOException {
        StatementDone s = new StatementDone();
        for (int f; (f = r.nextField()) != 0; ) {
            switch (f) {
                case 1: s.statementId = r.string(); break;
                case 3: s.matchedRows = r.zigzag(); break;
                case 4: s.affectedRows = r.zigzag(); break;
                case 5: s.verb = r.i32(); break;
                default: r.skipField();
            }
        }
        return s;
    }

    public static QueryDone queryDone(CompactReader r) throws IOException {
        QueryDone q = new QueryDone();
        for (int f; (f = r.nextField()) != 0; ) {
            switch (f) {
                case 1: q.parsed = r.zigzag(); break;
                case 2: q.succeeded = r.zigzag(); break;
                case 3: q.failed = r.zigzag(); break;
                case 4: q.seconds = r.f64(); break;
                default: r.skipField();
            }
        }
        return q;
    }

    /** RowDataResponse: every row as an array of Java values (see {@link #value}). */
    public static List<Object[]> rows(CompactReader r, int columns) throws IOException {
        List<Object[]> rows = new ArrayList<>();
        for (int f; (f = r.nextField()) != 0; ) {
            if (f != 1) { r.skipField(); continue; }
            int n = r.listBegin();
            for (int i = 0; i < n; i++) {
                Object[] row = null;
                r.structBegin();
                for (int g; (g = r.nextField()) != 0; ) {
                    if (g != 1) { r.skipField(); continue; }
                    int m = r.listBegin();
                    row = new Object[Math.max(m, columns)];
                    for (int k = 0; k < m; k++) row[k] = value(r);
                }
                r.structEnd();
                rows.add(row == null ? new Object[columns] : row);
            }
        }
        return rows;
    }

    /**
     * ColumnValue: null, Boolean, Long (all integer types), Double, BigDecimal, LocalDateTime,
     * LocalTime, LocalDate, Interval, String or byte[].
     */
    static Object value(CompactReader r) throws IOException {
        Object v = null;
        r.structBegin();
        for (int f; (f = r.nextField()) != 0; ) {
            switch (f) {
                case 1: if (r.bool()) v = null; break;
                case 2: v = r.bool(); break;
                case 3: case 4: case 5: case 6: v = r.zigzag(); break;
                case 7: v = r.f64(); break;
                case 8: { String s = r.string(); try { v = new BigDecimal(s.trim()); } catch (NumberFormatException e) { v = s; } break; }
                case 9: v = timestamp(r); break;
                case 10: v = time(r); break;
                case 11: v = date(r); break;
                case 12: v = interval(r); break;
                case 13: v = r.string(); break;
                case 14: v = r.binary(); break;
                default: r.skipField();
            }
        }
        r.structEnd();
        return v;
    }

    private static Object timestamp(CompactReader r) throws IOException {
        int y = 1, mo = 1, d = 1, h = 0, mi = 0, s = 0, ns = 0;
        r.structBegin();
        for (int f; (f = r.nextField()) != 0; ) {
            switch (f) {
                case 1: y = r.i32(); break; case 2: mo = r.i32(); break; case 3: d = r.i32(); break;
                case 4: h = r.i32(); break; case 5: mi = r.i32(); break; case 6: s = r.i32(); break;
                case 7: ns = r.i32(); break;
                default: r.skipField();
            }
        }
        r.structEnd();
        try {
            return LocalDateTime.of(y, mo, d, h, mi, s, ns);
        } catch (RuntimeException e) {     // a value java.time does not take: keep its text
            return String.format("%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, h, mi, s);
        }
    }

    private static Object time(CompactReader r) throws IOException {
        int h = 0, mi = 0, s = 0, ns = 0;
        r.structBegin();
        for (int f; (f = r.nextField()) != 0; ) {
            switch (f) {
                case 1: h = r.i32(); break; case 2: mi = r.i32(); break; case 3: s = r.i32(); break;
                case 4: ns = r.i32(); break;
                default: r.skipField();
            }
        }
        r.structEnd();
        try {
            return LocalTime.of(h, mi, s, ns);
        } catch (RuntimeException e) {
            return String.format("%02d:%02d:%02d", h, mi, s);
        }
    }

    private static Object date(CompactReader r) throws IOException {
        int y = 1, mo = 1, d = 1;
        r.structBegin();
        for (int f; (f = r.nextField()) != 0; ) {
            switch (f) {
                case 1: y = r.i32(); break; case 2: mo = r.i32(); break; case 3: d = r.i32(); break;
                default: r.skipField();
            }
        }
        r.structEnd();
        try {
            return LocalDate.of(y, mo, d);
        } catch (RuntimeException e) {
            return String.format("%04d-%02d-%02d", y, mo, d);
        }
    }

    private static Interval interval(CompactReader r) throws IOException {
        Interval v = new Interval();
        r.structBegin();
        for (int f; (f = r.nextField()) != 0; ) {
            switch (f) {
                case 1: v.type = r.i32(); break; case 2: v.negative = r.bool(); break;
                case 3: v.year = r.zigzag(); break; case 4: v.month = r.zigzag(); break;
                case 5: v.day = r.zigzag(); break; case 6: v.hour = r.zigzag(); break;
                case 7: v.minute = r.zigzag(); break; case 8: v.second = r.zigzag(); break;
                case 9: v.nanos = r.zigzag(); break;
                default: r.skipField();
            }
        }
        r.structEnd();
        return v;
    }
}

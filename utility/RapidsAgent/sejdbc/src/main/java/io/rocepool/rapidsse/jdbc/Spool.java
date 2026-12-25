package io.rocepool.rapidsse.jdbc;

import java.io.BufferedWriter;
import java.io.IOException;
import java.math.BigDecimal;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.sql.SQLException;
import java.sql.SQLFeatureNotSupportedException;
import java.time.LocalDate;
import java.time.LocalDateTime;
import java.time.LocalTime;
import java.util.ArrayList;
import java.util.List;
import java.util.UUID;

/**
 * INSERT for an engine without one. RapidsSE takes rows only through LOAD, which reads a
 * delimited file on the node. When the property insertspooldir names a directory the client and
 * the node share, the driver writes the rows of an {@code INSERT INTO t [(columns)] VALUES (...)}
 * to a file there, issues LOAD for it and removes the file. A PreparedStatement batch becomes one
 * file and one LOAD.
 */
final class Spool {
    private Spool() { }

    static final Object PARAM = new Object();

    static final class Insert {
        String table;
        List<String> columns;                               // null: values are in table order
        final List<List<Object>> rows = new ArrayList<>();  // PARAM or a normalised literal value
        int params;

        int rowsPerExecution() {
            return rows.size();
        }
    }

    // --------------------------------------------------------------------------------- parsing

    private static final class Tok {
        final char kind;      // w word, q quoted identifier, s string, n number, p punctuation, e end
        final String text;

        Tok(char kind, String text) {
            this.kind = kind;
            this.text = text;
        }

        boolean is(String word) {
            return kind == 'w' && text.equalsIgnoreCase(word);
        }

        boolean p(char c) {
            return kind == 'p' && text.charAt(0) == c;
        }
    }

    private static List<Tok> tokens(String sql) throws SQLException {
        List<Tok> out = new ArrayList<>();
        int n = sql.length(), i = 0;
        while (i < n) {
            char c = sql.charAt(i);
            if (Character.isWhitespace(c)) { i++; continue; }
            if (c == '-' && i + 1 < n && sql.charAt(i + 1) == '-') { int e = sql.indexOf('\n', i); i = e < 0 ? n : e + 1; continue; }
            if (c == '/' && i + 1 < n && sql.charAt(i + 1) == '*') { int e = sql.indexOf("*/", i + 2); i = e < 0 ? n : e + 2; continue; }
            if (c == '\'' || c == '"' || c == '`') {
                StringBuilder s = new StringBuilder();
                int e = i + 1;
                boolean closed = false;
                while (e < n) {
                    char d = sql.charAt(e);
                    if (d == c) {
                        if (c != '`' && e + 1 < n && sql.charAt(e + 1) == c) { s.append(c); e += 2; continue; }
                        closed = true;
                        break;
                    }
                    s.append(d);
                    e++;
                }
                if (!closed) throw notSupported("an unterminated quote");
                out.add(new Tok(c == '\'' ? 's' : 'q', s.toString()));
                i = e + 1;
                continue;
            }
            if (Character.isDigit(c) || (c == '.' && i + 1 < n && Character.isDigit(sql.charAt(i + 1)))) {
                int e = i;
                while (e < n && (Character.isDigit(sql.charAt(e)) || sql.charAt(e) == '.')) e++;
                if (e < n && (sql.charAt(e) == 'e' || sql.charAt(e) == 'E')) {
                    int f = e + 1;
                    if (f < n && (sql.charAt(f) == '+' || sql.charAt(f) == '-')) f++;
                    if (f < n && Character.isDigit(sql.charAt(f))) { while (f < n && Character.isDigit(sql.charAt(f))) f++; e = f; }
                }
                out.add(new Tok('n', sql.substring(i, e)));
                i = e;
                continue;
            }
            if (Character.isLetter(c) || c == '_') {
                int e = i;
                while (e < n && (Character.isLetterOrDigit(sql.charAt(e)) || sql.charAt(e) == '_' || sql.charAt(e) == '$')) e++;
                out.add(new Tok('w', sql.substring(i, e)));
                i = e;
                continue;
            }
            out.add(new Tok('p', String.valueOf(c)));
            i++;
        }
        out.add(new Tok('e', ""));
        return out;
    }

    private static SQLFeatureNotSupportedException notSupported(String what) {
        return new SQLFeatureNotSupportedException("RapidsSE has no INSERT statement, and the driver runs only the form "
                + "INSERT INTO table [(columns)] VALUES (literals or ?)[, (...)] as a LOAD; found " + what, "0A000");
    }

    /** @return the parsed INSERT, or null when the text is not an INSERT statement */
    static Insert parse(String sql) throws SQLException {
        if (sql == null || !SeConnection.startsWithWord(sql, "insert")) return null;
        List<Tok> t = tokens(sql);
        int i = 1;
        if (!t.get(i).is("into")) throw notSupported("'" + t.get(i).text + "' after INSERT");
        i++;
        Insert ins = new Insert();
        StringBuilder name = new StringBuilder();
        while (true) {
            Tok k = t.get(i);
            if (k.kind != 'w' && k.kind != 'q') throw notSupported("'" + k.text + "' where the table name belongs");
            name.append(k.kind == 'q' ? "`" + k.text + "`" : k.text);
            i++;
            if (t.get(i).p('.')) { name.append('.'); i++; } else break;
        }
        ins.table = name.toString();
        if (t.get(i).p('(')) {
            ins.columns = new ArrayList<>();
            i++;
            while (true) {
                Tok k = t.get(i++);
                if (k.kind != 'w' && k.kind != 'q') throw notSupported("'" + k.text + "' in the column list");
                ins.columns.add(k.text);
                Tok sep = t.get(i++);
                if (sep.p(')')) break;
                if (!sep.p(',')) throw notSupported("'" + sep.text + "' in the column list");
            }
        }
        if (!t.get(i).is("values")) throw notSupported("'" + t.get(i).text + "' where VALUES belongs (INSERT ... SELECT is not run by the driver)");
        i++;
        while (true) {
            if (!t.get(i).p('(')) throw notSupported("'" + t.get(i).text + "' where a row of values belongs");
            i++;
            List<Object> row = new ArrayList<>();
            while (true) {
                Tok k = t.get(i++);
                boolean neg = false;
                if (k.p('-') || k.p('+')) { neg = k.p('-'); k = t.get(i++); if (k.kind != 'n') throw notSupported("a sign before '" + k.text + "'"); }
                if (k.p('?')) { row.add(PARAM); ins.params++; }
                else if (k.kind == 'n') {
                    try {
                        BigDecimal d = new BigDecimal(k.text);
                        if (neg) d = d.negate();
                        row.add(k.text.matches("\\d+") && d.precision() <= 18 ? (Object) d.longValueExact() : (Object) d);
                    } catch (RuntimeException e) {
                        throw notSupported("the number '" + k.text + "'");
                    }
                }
                else if (k.kind == 's') row.add(k.text);
                else if (k.is("null")) row.add(null);
                else if (k.is("true")) row.add(Boolean.TRUE);
                else if (k.is("false")) row.add(Boolean.FALSE);
                else if ((k.is("date") || k.is("time") || k.is("timestamp")) && t.get(i).kind == 's') {
                    String v = t.get(i++).text.trim();
                    try {
                        row.add(k.is("date") ? (Object) LocalDate.parse(v) : k.is("time") ? (Object) LocalTime.parse(v)
                                : (Object) LocalDateTime.parse(v.replace(' ', 'T')));
                    } catch (RuntimeException e) {
                        throw new SQLException("invalid " + k.text.toUpperCase() + " literal '" + v + "'", "22007");
                    }
                }
                else throw notSupported("'" + k.text + "' as a value (expressions are not run by the driver)");
                Tok sep = t.get(i++);
                if (sep.p(')')) break;
                if (!sep.p(',')) throw notSupported("'" + sep.text + "' between values");
            }
            ins.rows.add(row);
            if (t.get(i).p(',')) { i++; continue; }
            break;
        }
        if (t.get(i).p(';')) i++;
        if (t.get(i).kind != 'e') throw notSupported("'" + t.get(i).text + "' after the values (one INSERT per statement)");
        int width = ins.rows.get(0).size();
        for (List<Object> r : ins.rows)
            if (r.size() != width) throw new SQLException("the rows of the INSERT have different numbers of values", "21S01");
        if (ins.columns != null && ins.columns.size() != width)
            throw new SQLException("the INSERT names " + ins.columns.size() + " columns and gives " + width + " values", "21S01");
        return ins;
    }

    // --------------------------------------------------------------------------------- running

    /**
     * @param paramRows one array of parameter values per execution; null for a statement without parameters
     * @return the number of rows RapidsSE loaded
     */
    static long run(SeConnection conn, Insert ins, List<Object[]> paramRows) throws SQLException {
        conn.checkOpen();
        Config cfg = conn.cfg;
        if (cfg.spoolDir.isEmpty())
            throw new SQLFeatureNotSupportedException("RapidsSE has no INSERT statement: rows are added with LOAD from a file on the node. "
                    + "To let the driver run INSERT ... VALUES as a LOAD, set the connection property " + Config.INSERTSPOOLDIR
                    + " to a directory this client and the RapidsSE node share (and " + Config.INSERTSPOOLSERVERDIR
                    + " to the node's path of it when that differs).", "0A000");
        if (paramRows == null) {
            if (ins.params > 0) throw new SQLException("the INSERT has parameter markers: use a PreparedStatement", "07001");
            paramRows = new ArrayList<>();
            paramRows.add(new Object[0]);
        }
        // the position in the table of every given value
        List<SeConnection.Col> cols = conn.columnsOf(ins.table);
        int[] position = null;
        int given = ins.rows.get(0).size();
        if (ins.columns != null) {
            position = new int[ins.columns.size()];
            boolean[] seen = new boolean[cols.size()];
            for (int c = 0; c < position.length; c++) {
                int at = -1;
                for (int k = 0; k < cols.size(); k++) if (cols.get(k).name.equalsIgnoreCase(ins.columns.get(c))) at = k;
                if (at < 0) throw new SQLException("table " + ins.table + " has no column '" + ins.columns.get(c) + "'", "42S22");
                if (seen[at]) throw new SQLException("column '" + ins.columns.get(c) + "' is named twice in the INSERT", "42S21");
                seen[at] = true;
                position[c] = at;
            }
            for (int k = 0; k < cols.size(); k++)
                if (!seen[k] && !cols.get(k).nullable)
                    throw new SQLException("column '" + cols.get(k).name + "' of " + ins.table + " is NOT NULL and the INSERT gives it no value", "23502");
        } else if (given != cols.size()) {
            throw new SQLException("table " + ins.table + " has " + cols.size() + " columns and the INSERT gives " + given + " values", "21S01");
        }
        int width = cols.size();
        String serverDir = cfg.spoolServerDir;
        if (serverDir.indexOf('"') >= 0 || serverDir.indexOf('\\') >= 0 || serverDir.indexOf('\n') >= 0)
            throw new SQLException("the spool directory path contains a character LOAD cannot take: " + serverDir, "HY000");
        String fileName = "sejdbc-" + UUID.randomUUID() + ".tbl";
        Path file = Paths.get(cfg.spoolDir, fileName);
        long sent = 0;
        try {
            try (BufferedWriter w = Files.newBufferedWriter(file, StandardCharsets.UTF_8)) {
                StringBuilder line = new StringBuilder(256);
                String[] fields = new String[width];
                for (Object[] params : paramRows) {
                    int p = 0;
                    for (List<Object> row : ins.rows) {
                        sent++;
                        java.util.Arrays.fill(fields, "");
                        for (int c = 0; c < row.size(); c++) {
                            Object v = row.get(c);
                            if (v == PARAM) v = params[p++];
                            int at = position == null ? c : position[c];
                            fields[at] = field(Limits.fit(cols.get(at), v, sent));
                        }
                        line.setLength(0);
                        for (String f : fields) line.append(f).append('|');
                        line.append('\n');
                        w.append(line);
                    }
                }
            }
            String path = serverDir.endsWith("/") ? serverDir + fileName : serverDir + "/" + fileName;
            long loaded = conn.update("load " + ins.table + " \"" + path + "\" <field_delimiter> = \"|\";");
            // LOAD drops a row it cannot read without an error: never let that pass as success
            if (loaded != sent)
                throw new SQLException("RapidsSE loaded " + loaded + " of the " + sent + " rows of the INSERT into " + ins.table
                        + "; the others were dropped by LOAD and the loaded ones stay in the table", "22000");
            return loaded;
        } catch (IOException e) {
            throw new SQLException("cannot write the rows of the INSERT to the spool directory " + cfg.spoolDir + ": " + e, "HY000", e);
        } finally {
            try { Files.deleteIfExists(file); } catch (IOException ignored) { }
        }
    }

    /**
     * A value as a field of the load file: '|' separates fields, a backslash escapes the next
     * character, and an empty field is NULL (so an empty string is stored as NULL).
     */
    static String field(Object v) {
        if (v == null) return "";
        if (v instanceof String) {
            String s = (String) v;
            // LOAD reads the bare word null, in any case, as NULL; with one character escaped it is text
            if (s.equalsIgnoreCase("null")) return s.substring(0, 3) + '\\' + s.substring(3);
            StringBuilder b = null;
            for (int i = 0; i < s.length(); i++) {
                char c = s.charAt(i);
                // quotes too: LOAD strips a pair of quotes around a field, and drops a row whose field is one quote
                if (c == '\\' || c == '|' || c == '\n' || c == '\r' || c == '"' || c == '\'') {
                    if (b == null) b = new StringBuilder(s.length() + 8).append(s, 0, i);
                    b.append('\\');
                }
                if (b != null) b.append(c);
            }
            return b == null ? s : b.toString();
        }
        if (v instanceof BigDecimal) return ((BigDecimal) v).toPlainString();
        if (v instanceof Double) return v.toString();          // 1.7976931348623157E308, not 309 digits: LOAD drops those
        if (v instanceof LocalDateTime) return Literal.timestamp((LocalDateTime) v);
        if (v instanceof LocalTime) return Literal.time((LocalTime) v);
        return v.toString();        // Long, Boolean, LocalDate
    }
}

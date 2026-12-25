package io.rocepool.rapidsse.jdbc;

import io.rocepool.rapidsse.jdbc.wire.Msg;
import io.rocepool.rapidsse.jdbc.wire.Msg.DataType;

import java.sql.Connection;
import java.sql.DatabaseMetaData;
import java.sql.ResultSet;
import java.sql.SQLException;
import java.sql.Types;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Pattern;

/**
 * Database metadata, read from the system tables of RapidsSE (tableOfTables, views, columns,
 * indexColumns, catalog, schema): see SeConnection.systemTable.
 */
final class SeDatabaseMetaData extends BaseDatabaseMetaData {
    static final String CATALOG = "rapids", SCHEMA = "public";
    private static final Set<String> SYSTEM_TABLES = new HashSet<>(Arrays.asList("catalog", "cluster", "columns",
            "indexcolumns", "nodes", "schema", "sessions", "tableindexes", "tableoftables", "views"));

    private final SeConnection conn;

    SeDatabaseMetaData(SeConnection conn) {
        this.conn = conn;
    }

    // ---------------------------------------------------------------------------------- helpers

    private static ResultSet result(Object[][] cols, List<Object[]> rows) {
        List<Msg.Column> c = new ArrayList<>();
        for (Object[] d : cols) c.add(new Msg.Column((String) d[0], (DataType) d[1]));
        return new SeResultSet(c, rows);
    }

    private static final DataType S = DataType.VARCHAR, I = DataType.INTEGER, B = DataType.BOOLEAN;

    @Override ResultSet emptyResult(String method) {
        Object[][] cols = EMPTY_SHAPES.get(method);
        return result(cols != null ? cols : new Object[][] {{"TABLE_CAT", S}, {"TABLE_SCHEM", S}, {"TABLE_NAME", S}}, new ArrayList<>());
    }

    private static final Map<String, Object[][]> EMPTY_SHAPES = new LinkedHashMap<>();
    static {
        EMPTY_SHAPES.put("getPrimaryKeys", new Object[][] {{"TABLE_CAT", S}, {"TABLE_SCHEM", S}, {"TABLE_NAME", S}, {"COLUMN_NAME", S}, {"KEY_SEQ", I}, {"PK_NAME", S}});
        Object[][] keys = {{"PKTABLE_CAT", S}, {"PKTABLE_SCHEM", S}, {"PKTABLE_NAME", S}, {"PKCOLUMN_NAME", S}, {"FKTABLE_CAT", S}, {"FKTABLE_SCHEM", S},
            {"FKTABLE_NAME", S}, {"FKCOLUMN_NAME", S}, {"KEY_SEQ", I}, {"UPDATE_RULE", I}, {"DELETE_RULE", I}, {"FK_NAME", S}, {"PK_NAME", S}, {"DEFERRABILITY", I}};
        EMPTY_SHAPES.put("getImportedKeys", keys);
        EMPTY_SHAPES.put("getExportedKeys", keys);
        EMPTY_SHAPES.put("getCrossReference", keys);
        EMPTY_SHAPES.put("getProcedures", new Object[][] {{"PROCEDURE_CAT", S}, {"PROCEDURE_SCHEM", S}, {"PROCEDURE_NAME", S}, {"RESERVED1", S}, {"RESERVED2", S}, {"RESERVED3", S}, {"REMARKS", S}, {"PROCEDURE_TYPE", I}, {"SPECIFIC_NAME", S}});
        EMPTY_SHAPES.put("getFunctions", new Object[][] {{"FUNCTION_CAT", S}, {"FUNCTION_SCHEM", S}, {"FUNCTION_NAME", S}, {"REMARKS", S}, {"FUNCTION_TYPE", I}, {"SPECIFIC_NAME", S}});
        EMPTY_SHAPES.put("getUDTs", new Object[][] {{"TYPE_CAT", S}, {"TYPE_SCHEM", S}, {"TYPE_NAME", S}, {"CLASS_NAME", S}, {"DATA_TYPE", I}, {"REMARKS", S}, {"BASE_TYPE", I}});
        EMPTY_SHAPES.put("getTablePrivileges", new Object[][] {{"TABLE_CAT", S}, {"TABLE_SCHEM", S}, {"TABLE_NAME", S}, {"GRANTOR", S}, {"GRANTEE", S}, {"PRIVILEGE", S}, {"IS_GRANTABLE", S}});
        EMPTY_SHAPES.put("getColumnPrivileges", new Object[][] {{"TABLE_CAT", S}, {"TABLE_SCHEM", S}, {"TABLE_NAME", S}, {"COLUMN_NAME", S}, {"GRANTOR", S}, {"GRANTEE", S}, {"PRIVILEGE", S}, {"IS_GRANTABLE", S}});
        Object[][] rowId = {{"SCOPE", I}, {"COLUMN_NAME", S}, {"DATA_TYPE", I}, {"TYPE_NAME", S}, {"COLUMN_SIZE", I}, {"BUFFER_LENGTH", I}, {"DECIMAL_DIGITS", I}, {"PSEUDO_COLUMN", I}};
        EMPTY_SHAPES.put("getBestRowIdentifier", rowId);
        EMPTY_SHAPES.put("getVersionColumns", rowId);
        EMPTY_SHAPES.put("getSuperTables", new Object[][] {{"TABLE_CAT", S}, {"TABLE_SCHEM", S}, {"TABLE_NAME", S}, {"SUPERTABLE_NAME", S}});
        EMPTY_SHAPES.put("getSuperTypes", new Object[][] {{"TYPE_CAT", S}, {"TYPE_SCHEM", S}, {"TYPE_NAME", S}, {"SUPERTYPE_CAT", S}, {"SUPERTYPE_SCHEM", S}, {"SUPERTYPE_NAME", S}});
        EMPTY_SHAPES.put("getClientInfoProperties", new Object[][] {{"NAME", S}, {"MAX_LEN", I}, {"DEFAULT_VALUE", S}, {"DESCRIPTION", S}});
    }

    /** A JDBC name pattern ('%' any run, '_' any one character, '\' escapes); names compare without case. */
    private static Pattern like(String pattern) {
        if (pattern == null) return null;
        StringBuilder re = new StringBuilder();
        for (int i = 0; i < pattern.length(); i++) {
            char c = pattern.charAt(i);
            if (c == '\\' && i + 1 < pattern.length()) re.append(Pattern.quote(String.valueOf(pattern.charAt(++i))));
            else if (c == '%') re.append(".*");
            else if (c == '_') re.append('.');
            else re.append(Pattern.quote(String.valueOf(c)));
        }
        return Pattern.compile(re.toString(), Pattern.CASE_INSENSITIVE | Pattern.DOTALL);
    }

    private static boolean matches(Pattern p, Object name) {
        return p == null || (name != null && p.matcher(name.toString()).matches());
    }

    private static boolean same(String wanted, Object name) {
        return wanted == null || (name != null && wanted.equalsIgnoreCase(name.toString()));
    }

    private static String str(Object o) {
        return o == null ? null : o.toString();
    }

    private static int num(Object o) {
        return o instanceof Number ? ((Number) o).intValue() : 0;
    }

    // --------------------------------------------------------------------------- product, driver

    @Override public Connection getConnection() {
        return conn;
    }

    @Override public String getDatabaseProductName() {
        return "RapidsSE";
    }

    @Override public String getDatabaseProductVersion() {
        return conn.server.serverVersion;
    }

    private int versionPart(int index) {
        String[] p = conn.server.serverVersion.split("[^0-9]+");
        int k = 0;
        for (String s : p) {
            if (s.isEmpty()) continue;
            if (k++ == index) { try { return Integer.parseInt(s); } catch (NumberFormatException e) { return 0; } }
        }
        return 0;
    }

    @Override public int getDatabaseMajorVersion() {
        return versionPart(0);
    }

    @Override public int getDatabaseMinorVersion() {
        return versionPart(1);
    }

    @Override public String getDriverName() {
        return Driver.NAME;
    }

    @Override public String getDriverVersion() {
        return Driver.VERSION;
    }

    @Override public int getDriverMajorVersion() {
        return Driver.MAJOR;
    }

    @Override public int getDriverMinorVersion() {
        return Driver.MINOR;
    }

    @Override public int getJDBCMajorVersion() {
        return 4;
    }

    @Override public int getJDBCMinorVersion() {
        return 2;
    }

    @Override public String getURL() {
        return conn.url;
    }

    @Override public String getUserName() {
        return conn.cfg.user;
    }

    // ------------------------------------------------------------------------- what is supported

    @Override public boolean allTablesAreSelectable() { return true; }
    @Override public boolean nullPlusNonNullIsNull() { return true; }
    @Override public boolean storesMixedCaseIdentifiers() { return true; }      // kept as written, compared without case
    @Override public boolean storesMixedCaseQuotedIdentifiers() { return true; }
    @Override public String getIdentifierQuoteString() { return "`"; }
    @Override public String getSearchStringEscape() { return "\\"; }
    @Override public String getCatalogTerm() { return "catalog"; }
    @Override public String getSchemaTerm() { return "schema"; }
    @Override public String getProcedureTerm() { return "procedure"; }
    @Override public String getCatalogSeparator() { return "."; }
    @Override public boolean isCatalogAtStart() { return true; }
    @Override public boolean supportsColumnAliasing() { return true; }
    @Override public boolean supportsTableCorrelationNames() { return true; }
    @Override public boolean supportsExpressionsInOrderBy() { return true; }
    @Override public boolean supportsGroupBy() { return true; }
    @Override public boolean supportsNonNullableColumns() { return true; }
    @Override public boolean supportsOuterJoins() { return true; }
    @Override public boolean supportsLimitedOuterJoins() { return true; }
    @Override public boolean supportsSubqueriesInComparisons() { return true; }
    @Override public boolean supportsSubqueriesInExists() { return true; }
    @Override public boolean supportsSubqueriesInIns() { return true; }
    @Override public boolean supportsCorrelatedSubqueries() { return true; }
    @Override public boolean supportsMultipleResultSets() { return true; }
    @Override public boolean supportsBatchUpdates() { return true; }
    @Override public boolean supportsStatementPooling() { return false; }
    @Override public boolean supportsTransactions() { return false; }
    @Override public int getDefaultTransactionIsolation() { return Connection.TRANSACTION_NONE; }
    @Override public boolean supportsTransactionIsolationLevel(int level) { return level == Connection.TRANSACTION_NONE; }
    @Override public boolean supportsResultSetType(int type) { return type == ResultSet.TYPE_FORWARD_ONLY; }
    @Override public boolean supportsResultSetConcurrency(int type, int concurrency) { return type == ResultSet.TYPE_FORWARD_ONLY && concurrency == ResultSet.CONCUR_READ_ONLY; }
    @Override public boolean supportsResultSetHoldability(int holdability) { return holdability == ResultSet.HOLD_CURSORS_OVER_COMMIT; }
    @Override public int getResultSetHoldability() { return ResultSet.HOLD_CURSORS_OVER_COMMIT; }
    @Override public int getSQLStateType() { return DatabaseMetaData.sqlStateSQL; }
    @Override public boolean isReadOnly() { return false; }
    @Override public boolean usesLocalFiles() { return false; }

    // ----------------------------------------------------------------------------------- objects

    @Override public ResultSet getCatalogs() throws SQLException {
        List<Object[]> rows = new ArrayList<>();
        for (Object[] r : conn.systemTable("catalog", "CatalogName")) rows.add(new Object[] {str(r[0])});
        if (rows.isEmpty()) rows.add(new Object[] {CATALOG});
        return result(new Object[][] {{"TABLE_CAT", S}}, rows);
    }

    @Override public ResultSet getSchemas() throws SQLException {
        return getSchemas(null, null);
    }

    @Override public ResultSet getSchemas(String catalog, String schemaPattern) throws SQLException {
        Pattern p = like(schemaPattern);
        List<Object[]> rows = new ArrayList<>();
        for (Object[] r : conn.systemTable("schema", "CatalogName", "SchemaName"))
            if (same(emptyAsNull(catalog), r[0]) && matches(p, r[1])) rows.add(new Object[] {str(r[1]), str(r[0])});
        return result(new Object[][] {{"TABLE_SCHEM", S}, {"TABLE_CATALOG", S}}, rows);
    }

    private static String emptyAsNull(String s) {
        return s == null || s.isEmpty() ? null : s;
    }

    @Override public ResultSet getTableTypes() {
        List<Object[]> rows = new ArrayList<>();
        for (String t : new String[] {"SYSTEM TABLE", "TABLE", "VIEW"}) rows.add(new Object[] {t});
        return result(new Object[][] {{"TABLE_TYPE", S}}, rows);
    }

    @Override public ResultSet getTables(String catalog, String schemaPattern, String tablePattern, String[] types) throws SQLException {
        Pattern sp = like(schemaPattern), tp = like(tablePattern);
        Set<String> wanted = types == null ? null : new HashSet<>();
        if (types != null) for (String t : types) if (t != null) wanted.add(t.toUpperCase(Locale.ROOT));
        Map<String, Object[]> byName = new LinkedHashMap<>();
        for (Object[] r : conn.systemTable("tableOfTables", "catalogName", "schemaName", "tableName")) {
            String name = str(r[2]);
            if (name == null) continue;
            byName.put(name.toLowerCase(Locale.ROOT), new Object[] {str(r[0]), str(r[1]), name,
                    SYSTEM_TABLES.contains(name.toLowerCase(Locale.ROOT)) ? "SYSTEM TABLE" : "TABLE"});
        }
        try {
            for (Object[] r : conn.systemTable("views", "catalogName", "schemaName", "viewName")) {
                String name = str(r[2]);
                if (name != null) byName.put(name.toLowerCase(Locale.ROOT), new Object[] {str(r[0]), str(r[1]), name, "VIEW"});
            }
        } catch (SQLException ignored) {
            // a server without the views table
        }
        List<Object[]> rows = new ArrayList<>();
        for (Object[] t : byName.values()) {
            if (!same(emptyAsNull(catalog), t[0]) || !matches(sp, t[1]) || !matches(tp, t[2])) continue;
            if (wanted != null && !wanted.contains(t[3])) continue;
            rows.add(new Object[] {t[0], t[1], t[2], t[3], null, null, null, null, null, null});
        }
        rows.sort(Comparator.comparing((Object[] r) -> (String) r[3]).thenComparing(r -> ((String) r[2]).toLowerCase(Locale.ROOT)));
        return result(new Object[][] {{"TABLE_CAT", S}, {"TABLE_SCHEM", S}, {"TABLE_NAME", S}, {"TABLE_TYPE", S}, {"REMARKS", S},
            {"TYPE_CAT", S}, {"TYPE_SCHEM", S}, {"TYPE_NAME", S}, {"SELF_REFERENCING_COL_NAME", S}, {"REF_GENERATION", S}}, rows);
    }

    private static int jdbcTypeOf(String typeName) {
        switch (typeName.toUpperCase(Locale.ROOT)) {
            case "BOOLEAN": return Types.BOOLEAN;
            case "INTEGER": return Types.BIGINT;        // RapidsSE integers are 64 bit
            case "DECIMAL": return Types.DECIMAL;
            case "FLOAT": return Types.DOUBLE;
            case "DATE": return Types.DATE;
            case "TIME": return Types.TIME;
            case "TIMESTAMP": return Types.TIMESTAMP;
            case "VARBINARY": case "BINARY": case "BLOB": return Types.VARBINARY;
            default: return Types.VARCHAR;
        }
    }

    @Override public ResultSet getColumns(String catalog, String schemaPattern, String tablePattern, String columnPattern) throws SQLException {
        Pattern sp = like(schemaPattern), tp = like(tablePattern), cp = like(columnPattern);
        List<Object[]> rows = new ArrayList<>();
        for (Object[] r : conn.systemTable("columns", "CatalogName", "SchemaName", "TableName", "ColumnNumber", "Name", "Type", "Scale", "Length", "Nullable")) {
            if (!same(emptyAsNull(catalog), r[0]) || !matches(sp, r[1]) || !matches(tp, r[2]) || !matches(cp, r[4])) continue;
            String typeName = str(r[5]) == null ? "VARCHAR" : str(r[5]);
            int type = jdbcTypeOf(typeName);
            boolean nullable = !Boolean.FALSE.equals(r[8]);
            int size = type == Types.DATE ? 10 : type == Types.TIME ? 15 : type == Types.TIMESTAMP ? 26 : type == Types.BOOLEAN ? 1 : num(r[7]);
            rows.add(new Object[] {str(r[0]), str(r[1]), str(r[2]), str(r[4]), (long) type, typeName, (long) size, null,
                type == Types.DECIMAL ? (Object) (long) num(r[6]) : null, 10L,
                (long) (nullable ? DatabaseMetaData.columnNullable : DatabaseMetaData.columnNoNulls), null, null, null, null,
                type == Types.VARCHAR ? (Object) (long) size : null, (long) num(r[3]) + 1, nullable ? "YES" : "NO",
                null, null, null, null, "NO", "NO"});
        }
        rows.sort(Comparator.comparing((Object[] r) -> ((String) r[2]).toLowerCase(Locale.ROOT)).thenComparing(r -> (Long) r[16]));
        return result(new Object[][] {{"TABLE_CAT", S}, {"TABLE_SCHEM", S}, {"TABLE_NAME", S}, {"COLUMN_NAME", S}, {"DATA_TYPE", I},
            {"TYPE_NAME", S}, {"COLUMN_SIZE", I}, {"BUFFER_LENGTH", I}, {"DECIMAL_DIGITS", I}, {"NUM_PREC_RADIX", I}, {"NULLABLE", I},
            {"REMARKS", S}, {"COLUMN_DEF", S}, {"SQL_DATA_TYPE", I}, {"SQL_DATETIME_SUB", I}, {"CHAR_OCTET_LENGTH", I},
            {"ORDINAL_POSITION", I}, {"IS_NULLABLE", S}, {"SCOPE_CATALOG", S}, {"SCOPE_SCHEMA", S}, {"SCOPE_TABLE", S},
            {"SOURCE_DATA_TYPE", I}, {"IS_AUTOINCREMENT", S}, {"IS_GENERATEDCOLUMN", S}}, rows);
    }

    /** The indexes of a table with their columns. RapidsSE does not record uniqueness or statistics. */
    @Override public ResultSet getIndexInfo(String catalog, String schema, String table, boolean unique, boolean approximate) throws SQLException {
        List<Object[]> rows = new ArrayList<>();
        if (!unique) {
            for (Object[] r : conn.systemTable("indexColumns", "CatalogName", "SchemaName", "TableName", "IndexName", "ColumnName", "ColumnNo")) {
                if (!same(emptyAsNull(catalog), r[0]) || !same(emptyAsNull(schema), r[1]) || !same(table, r[2])) continue;
                rows.add(new Object[] {str(r[0]), str(r[1]), str(r[2]), Boolean.TRUE, null, str(r[3]), (long) DatabaseMetaData.tableIndexOther,
                    (long) num(r[5]) + 1, str(r[4]), "A", 0L, 0L, null});
            }
            rows.sort(Comparator.comparing((Object[] r) -> String.valueOf(r[5])).thenComparing(r -> (Long) r[7]));
        }
        return result(new Object[][] {{"TABLE_CAT", S}, {"TABLE_SCHEM", S}, {"TABLE_NAME", S}, {"NON_UNIQUE", B}, {"INDEX_QUALIFIER", S},
            {"INDEX_NAME", S}, {"TYPE", I}, {"ORDINAL_POSITION", I}, {"COLUMN_NAME", S}, {"ASC_OR_DESC", S}, {"CARDINALITY", I},
            {"PAGES", I}, {"FILTER_CONDITION", S}}, rows);
    }

    @Override public ResultSet getTypeInfo() {
        Object[][] t = {
            // name, jdbc type, precision, literal prefix, suffix, create params, case sensitive, unsigned
            {"BOOLEAN", Types.BOOLEAN, 1, null, null, null, false, true},
            {"INTEGER", Types.BIGINT, 19, null, null, null, false, false},
            {"DECIMAL", Types.DECIMAL, 38, null, null, "precision,scale", false, false},
            {"FLOAT", Types.DOUBLE, 15, null, null, null, false, false},
            {"DATE", Types.DATE, 10, "DATE '", "'", null, false, true},
            {"TIME", Types.TIME, 15, "TIME '", "'", null, false, true},
            {"TIMESTAMP", Types.TIMESTAMP, 26, "TIMESTAMP '", "'", null, false, true},
            {"VARCHAR", Types.VARCHAR, 64000, "'", "'", "length", true, true},
            {"CHAR", Types.VARCHAR, 64000, "'", "'", "length", true, true},
        };
        List<Object[]> rows = new ArrayList<>();
        for (Object[] x : t)
            rows.add(new Object[] {x[0], (long) (int) (Integer) x[1], (long) (int) (Integer) x[2], x[3], x[4], x[5],
                (long) DatabaseMetaData.typeNullable, x[6], (long) DatabaseMetaData.typeSearchable, x[7], Boolean.FALSE, Boolean.FALSE,
                x[0], 0L, x[0].equals("DECIMAL") ? 38L : 0L, null, null, 10L});
        rows.sort(Comparator.comparing(r -> (Long) r[1]));
        return result(new Object[][] {{"TYPE_NAME", S}, {"DATA_TYPE", I}, {"PRECISION", I}, {"LITERAL_PREFIX", S}, {"LITERAL_SUFFIX", S},
            {"CREATE_PARAMS", S}, {"NULLABLE", I}, {"CASE_SENSITIVE", B}, {"SEARCHABLE", I}, {"UNSIGNED_ATTRIBUTE", B},
            {"FIXED_PREC_SCALE", B}, {"AUTO_INCREMENT", B}, {"LOCAL_TYPE_NAME", S}, {"MINIMUM_SCALE", I}, {"MAXIMUM_SCALE", I},
            {"SQL_DATA_TYPE", I}, {"SQL_DATETIME_SUB", I}, {"NUM_PREC_RADIX", I}}, rows);
    }
}

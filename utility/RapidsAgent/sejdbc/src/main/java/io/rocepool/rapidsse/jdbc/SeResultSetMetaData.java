package io.rocepool.rapidsse.jdbc;

import io.rocepool.rapidsse.jdbc.wire.Msg;

import java.sql.ResultSetMetaData;
import java.sql.SQLException;
import java.sql.Types;
import java.util.List;

/** Column descriptions of a result set, from the RowMetadataResponse of its statement. */
final class SeResultSetMetaData extends BaseResultSetMetaData {
    private final List<Msg.Column> columns;

    SeResultSetMetaData(List<Msg.Column> columns) {
        this.columns = columns;
    }

    private Msg.Column col(int i) throws SQLException {
        if (i < 1 || i > columns.size()) throw new SQLException("column index " + i + " is outside 1.." + columns.size(), "42S22");
        return columns.get(i - 1);
    }

    static int jdbcType(Msg.DataType t) {
        switch (t) {
            case NULL: return Types.NULL;
            case BOOLEAN: return Types.BOOLEAN;
            case TINYINT: return Types.TINYINT;
            case SMALLINT: return Types.SMALLINT;
            case INTEGER: return Types.INTEGER;
            case BIGINT: return Types.BIGINT;
            case DECIMAL: return Types.DECIMAL;
            case FLOAT: return Types.DOUBLE;         // RapidsSE floats are double precision
            case DATE: return Types.DATE;
            case TIME: return Types.TIME;
            case TIMESTAMP: return Types.TIMESTAMP;
            case VARBINARY: return Types.VARBINARY;
            default: return Types.VARCHAR;           // VARCHAR, and intervals as their text
        }
    }

    static String className(Msg.DataType t) {
        switch (t) {
            case BOOLEAN: return "java.lang.Boolean";
            case TINYINT: case SMALLINT: case INTEGER: return "java.lang.Integer";
            case BIGINT: return "java.lang.Long";
            case DECIMAL: return "java.math.BigDecimal";
            case FLOAT: return "java.lang.Double";
            case DATE: return "java.sql.Date";
            case TIME: return "java.sql.Time";
            case TIMESTAMP: return "java.sql.Timestamp";
            case VARBINARY: return "[B";
            case NULL: return "java.lang.Object";
            default: return "java.lang.String";
        }
    }

    @Override public int getColumnCount() {
        return columns.size();
    }

    /** RapidsSE does not tell a column's name from its label: an alias is both. */
    @Override public String getColumnName(int i) throws SQLException {
        return col(i).name;
    }

    @Override public String getColumnLabel(int i) throws SQLException {
        return col(i).name;
    }

    @Override public int getColumnType(int i) throws SQLException {
        return jdbcType(col(i).type);
    }

    @Override public String getColumnTypeName(int i) throws SQLException {
        return col(i).type.name().replace('_', ' ');
    }

    @Override public String getColumnClassName(int i) throws SQLException {
        return className(col(i).type);
    }

    @Override public int getPrecision(int i) throws SQLException {
        Msg.Column c = col(i);
        switch (c.type) {
            case BOOLEAN: return 1;
            case DATE: return 10;
            case TIME: return 15;
            case TIMESTAMP: return 26;
            case FLOAT: return 15;
            default: return Math.max(0, c.precision);
        }
    }

    @Override public int getScale(int i) throws SQLException {
        Msg.Column c = col(i);
        if (c.type == Msg.DataType.DECIMAL) return Math.max(0, c.scale);
        return c.type == Msg.DataType.TIME || c.type == Msg.DataType.TIMESTAMP ? 6 : 0;
    }

    @Override public int getColumnDisplaySize(int i) throws SQLException {
        Msg.Column c = col(i);
        switch (c.type) {
            case BOOLEAN: return 5;
            case TINYINT: return 4;
            case SMALLINT: return 6;
            case INTEGER: return 11;
            case BIGINT: return 20;
            case DECIMAL: return Math.max(1, c.precision) + 2;
            case FLOAT: return 24;
            case DATE: return 10;
            case TIME: return 15;
            case TIMESTAMP: return 26;
            case VARCHAR: case VARBINARY: return c.precision > 0 ? c.precision : 64000;
            default: return 40;
        }
    }

    @Override public int isNullable(int i) throws SQLException {
        Boolean n = col(i).nullable;
        return n == null ? ResultSetMetaData.columnNullableUnknown : n ? ResultSetMetaData.columnNullable : ResultSetMetaData.columnNoNulls;
    }

    @Override public boolean isSigned(int i) throws SQLException {
        switch (col(i).type) {
            case TINYINT: case SMALLINT: case INTEGER: case BIGINT: case DECIMAL: case FLOAT: return true;
            default: return col(i).type.isInterval();
        }
    }

    @Override public boolean isAutoIncrement(int i) throws SQLException {
        return col(i).autoIncrement;
    }

    @Override public boolean isCaseSensitive(int i) throws SQLException {
        return col(i).type == Msg.DataType.VARCHAR;
    }

    @Override public boolean isSearchable(int i) throws SQLException {
        col(i);
        return true;
    }

    @Override public boolean isCurrency(int i) throws SQLException {
        col(i);
        return false;
    }

    @Override public boolean isReadOnly(int i) throws SQLException {
        col(i);
        return true;
    }

    @Override public boolean isWritable(int i) throws SQLException {
        col(i);
        return false;
    }

    @Override public boolean isDefinitelyWritable(int i) throws SQLException {
        col(i);
        return false;
    }

    // RapidsSE does not say which table a result column came from
    @Override public String getCatalogName(int i) throws SQLException {
        col(i);
        return "";
    }

    @Override public String getSchemaName(int i) throws SQLException {
        col(i);
        return "";
    }

    @Override public String getTableName(int i) throws SQLException {
        col(i);
        return "";
    }
}

package io.rocepool.rapidsse.jdbc;

import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.DriverPropertyInfo;
import java.sql.SQLException;
import java.sql.SQLFeatureNotSupportedException;
import java.util.Properties;
import java.util.logging.Logger;

/**
 * JDBC driver for RapidsSE (RapidsSE-RoCE), a type 4 driver that speaks wireline protocol
 * version 5 directly. URL: {@code jdbc:se://host[:port][,host[:port]...][?key=value&...]}.
 */
public final class Driver implements java.sql.Driver {
    public static final int MAJOR = 2, MINOR = 0;
    public static final String VERSION = "2.0.1";
    public static final String NAME = "RapidsSE-RoCE JDBC Driver";

    static {
        try {
            DriverManager.registerDriver(new Driver());
        } catch (SQLException e) {
            throw new ExceptionInInitializerError(e);
        }
    }

    @Override public Connection connect(String url, Properties info) throws SQLException {
        if (!acceptsURL(url)) return null;      // as the JDBC specification asks: not this driver's URL
        return new SeConnection(Config.parse(url, info), url);
    }

    @Override public boolean acceptsURL(String url) {
        return Config.accepts(url);
    }

    @Override public DriverPropertyInfo[] getPropertyInfo(String url, Properties info) throws SQLException {
        Config c = acceptsURL(url) ? Config.parse(url, info) : null;
        DriverPropertyInfo[] r = new DriverPropertyInfo[Config.KNOWN.length];
        for (int i = 0; i < r.length; i++) {
            String[] k = Config.KNOWN[i];
            r[i] = new DriverPropertyInfo(k[0], c != null && c.props.containsKey(k[0]) ? c.props.get(k[0]) : k[1]);
            r[i].description = k[2];
            r[i].required = false;
            if (k[1].equals("true") || k[1].equals("false")) r[i].choices = new String[] {"true", "false"};
        }
        return r;
    }

    @Override public int getMajorVersion() {
        return MAJOR;
    }

    @Override public int getMinorVersion() {
        return MINOR;
    }

    /** Not JDBC compliant: RapidsSE has no transactions and not the whole of SQL-92 entry level. */
    @Override public boolean jdbcCompliant() {
        return false;
    }

    @Override public Logger getParentLogger() throws SQLFeatureNotSupportedException {
        throw new SQLFeatureNotSupportedException("the RapidsSE JDBC driver does not use java.util.logging");
    }
}

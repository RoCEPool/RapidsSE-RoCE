package io.rocepool.rapidsse.jdbc;

import java.sql.SQLException;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Properties;

/**
 * A parsed connection URL with its properties.
 *
 * <pre>
 * connectionURL ::= 'jdbc:se:' ( hostAndPort properties? )?
 * hostAndPort   ::= '//' host (':' port)? ( ',' host (':' port)? )*
 * host          ::= hostName | hostIPv4Address | '[' hostIPv6Address ']'
 * properties    ::= '?' key '=' value ('&amp;' key '=' value)*
 * </pre>
 */
final class Config {
    static final String PREFIX = "jdbc:se:";
    static final int DEFAULT_PORT = 9123;

    // the properties of the RapidsSE JDBC specification
    static final String TCPNODELAY = "tcpnodelay", LOGINTIMEOUT = "logintimeout",
            CONTINUEBATCHONERROR = "continuebatchonerror", MAXROWSTORETURN = "maxrowstoreturn",
            ROWSPERROWDATARESPONSE = "rowsperrowdataresponse";
    // extensions of this driver
    static final String INSERTSPOOLDIR = "insertspooldir", INSERTSPOOLSERVERDIR = "insertspoolserverdir",
            UNSAFESTRINGLITERALS = "unsafestringliterals";

    static final String[][] KNOWN = {
        {TCPNODELAY, "true", "Disable the Nagle algorithm (TCP_NODELAY) on the connection."},
        {LOGINTIMEOUT, "0", "Seconds to wait for the TCP connection and the login; 0 waits without limit."},
        {CONTINUEBATCHONERROR, "false", "Keep executing the remaining statements of a batched query after one fails."},
        {MAXROWSTORETURN, "-1", "Upper limit of rows returned per statement; -1 returns all rows."},
        {ROWSPERROWDATARESPONSE, "10000", "Maximum number of rows the server puts in one RowDataResponse message."},
        {INSERTSPOOLDIR, "", "Extension: a directory shared with the RapidsSE node. When set, INSERT ... VALUES is run as a LOAD of a file written there."},
        {INSERTSPOOLSERVERDIR, "", "Extension: the path of insertspooldir as the RapidsSE node sees it, when it differs."},
        {UNSAFESTRINGLITERALS, "false", "Extension: send string parameters that contain a quote or a backslash as SQL literals anyway."},
        {"user", "", "Accepted and sent; RapidsSE does not authenticate."},
        {"password", "", "Accepted and sent; RapidsSE does not authenticate."},
    };

    final List<String[]> hosts = new ArrayList<>();      // {host, port}
    final Map<String, String> props = new LinkedHashMap<>();

    boolean tcpNoDelay = true, continueBatchOnError = false, unsafeStringLiterals = false;
    int loginTimeoutSeconds = 0, rowsPerRowDataResponse = 10000;
    long maxRowsToReturn = -1;
    String user = "", password = "", spoolDir = "", spoolServerDir = "";

    static boolean accepts(String url) {
        return url != null && url.regionMatches(true, 0, PREFIX, 0, PREFIX.length());
    }

    static Config parse(String url, Properties info) throws SQLException {
        Config c = new Config();
        String rest = url.substring(PREFIX.length());
        String hostPart = "", propPart = null;
        int q = rest.indexOf('?');
        if (q >= 0) { propPart = rest.substring(q + 1); rest = rest.substring(0, q); }
        if (rest.startsWith("//")) {
            hostPart = rest.substring(2);
            int slash = hostPart.indexOf('/');       // a default catalog/schema: RapidsSE has one of each
            if (slash >= 0) hostPart = hostPart.substring(0, slash);
        } else if (!rest.isEmpty() && !rest.startsWith("/")) {
            throw bad(url, "expected '//' before the host name");
        }
        for (String h : hostPart.split(",")) {
            h = h.trim();
            if (h.isEmpty()) continue;
            String host, port = null;
            if (h.startsWith("[")) {
                int e = h.indexOf(']');
                if (e < 0) throw bad(url, "IPv6 address without ']'");
                host = h.substring(1, e);
                String tail = h.substring(e + 1);
                if (tail.startsWith(":")) port = tail.substring(1); else if (!tail.isEmpty()) throw bad(url, "unexpected '" + tail + "' after the IPv6 address");
            } else {
                int colon = h.lastIndexOf(':');
                if (colon >= 0) { host = h.substring(0, colon); port = h.substring(colon + 1); } else host = h;
            }
            int p = DEFAULT_PORT;
            if (port != null) {
                try { p = Integer.parseInt(port.trim()); } catch (NumberFormatException e) { p = -1; }
                if (p < 1 || p > 65535) throw bad(url, "port '" + port + "'");
            }
            if (host.isEmpty()) throw bad(url, "empty host name");
            c.hosts.add(new String[] {host, String.valueOf(p)});
        }
        if (c.hosts.isEmpty()) c.hosts.add(new String[] {"localhost", String.valueOf(DEFAULT_PORT)});
        if (info != null) {
            for (Enumeration<?> e = info.propertyNames(); e.hasMoreElements(); ) {
                String k = String.valueOf(e.nextElement());
                String v = info.getProperty(k);
                c.props.put(k, v == null ? "" : v);
            }
        }
        if (propPart != null) parseProps(url, propPart, c.props);      // the URL wins over the Properties
        c.apply();
        return c;
    }

    /** key=value pairs separated by '&amp;'; keys and values may be quoted with ' or ". */
    private static void parseProps(String url, String s, Map<String, String> out) throws SQLException {
        int i = 0, n = s.length();
        while (i < n) {
            StringBuilder key = new StringBuilder(), val = new StringBuilder();
            StringBuilder cur = key;
            while (i < n) {
                char ch = s.charAt(i);
                if (ch == '\'' || ch == '"') {
                    int e = s.indexOf(ch, i + 1);
                    if (e < 0) throw bad(url, "unterminated quote in the properties");
                    cur.append(s, i + 1, e);
                    i = e + 1;
                } else if (ch == '=' && cur == key) { cur = val; i++; }
                else if (ch == '&') { i++; break; }
                else { cur.append(ch); i++; }
            }
            if (key.length() > 0) out.put(key.toString(), val.toString());
        }
    }

    private void apply() throws SQLException {
        tcpNoDelay = bool(TCPNODELAY, true);
        continueBatchOnError = bool(CONTINUEBATCHONERROR, false);
        unsafeStringLiterals = bool(UNSAFESTRINGLITERALS, false);
        loginTimeoutSeconds = (int) num(LOGINTIMEOUT, 0, 0, Integer.MAX_VALUE / 1000);
        rowsPerRowDataResponse = (int) num(ROWSPERROWDATARESPONSE, 10000, 1, Integer.MAX_VALUE);
        maxRowsToReturn = num(MAXROWSTORETURN, -1, -1, Long.MAX_VALUE);
        user = props.getOrDefault("user", "");
        password = props.getOrDefault("password", "");
        spoolDir = props.getOrDefault(INSERTSPOOLDIR, "");
        spoolServerDir = props.getOrDefault(INSERTSPOOLSERVERDIR, "");
        if (spoolServerDir.isEmpty()) spoolServerDir = spoolDir;
    }

    private boolean bool(String key, boolean dflt) throws SQLException {
        String v = props.get(key);
        if (v == null) return dflt;
        if (v.isEmpty() || v.equalsIgnoreCase("true")) return true;     // a key with no value switches it on
        if (v.equalsIgnoreCase("false")) return false;
        throw new SQLException("RapidsSE JDBC driver: property " + key + " must be true or false, not '" + v + "'", "08001");
    }

    private long num(String key, long dflt, long min, long max) throws SQLException {
        String v = props.get(key);
        if (v == null || v.isEmpty()) return dflt;
        try {
            long n = Long.parseLong(v.trim());
            if (n >= min && n <= max) return n;
        } catch (NumberFormatException ignored) { }
        throw new SQLException("RapidsSE JDBC driver: property " + key + " must be a number from " + min + ", not '" + v + "'", "08001");
    }

    private static SQLException bad(String url, String why) {
        return new SQLException("RapidsSE JDBC driver: invalid connection URL '" + url + "': " + why
                + ". Expected jdbc:se://host[:port][,host[:port]...][?key=value[&key=value...]]", "08001");
    }
}

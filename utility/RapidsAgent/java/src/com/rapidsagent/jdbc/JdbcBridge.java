package com.rapidsagent.jdbc;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.PreparedStatement;
import java.sql.ResultSet;
import java.sql.ResultSetMetaData;
import java.util.Base64;

/**
 * Minimal JDBC sidecar for the Python Agent Memory runtime.
 * Credentials are supplied by environment-backed launcher arguments and are
 * never logged. Every SQL operation uses a PreparedStatement.
 */
public final class JdbcBridge {
    private static String decode(String value) {
        return new String(Base64.getDecoder().decode(value), StandardCharsets.UTF_8);
    }

    private static String encode(String value) {
        return Base64.getEncoder().encodeToString(value.getBytes(StandardCharsets.UTF_8));
    }

    private static void bind(PreparedStatement statement, String[] fields) throws Exception {
        for (int index = 2; index < fields.length; index++) {
            String field = fields[index];
            if (field.equals("N:")) {
                statement.setObject(index - 1, null);
                continue;
            }
            if (field.length() < 2 || field.charAt(1) != ':') {
                throw new IllegalArgumentException("invalid parameter encoding");
            }
            String value = decode(field.substring(2));
            switch (field.charAt(0)) {
                case 'I': statement.setLong(index - 1, Long.parseLong(value)); break;
                case 'F': statement.setDouble(index - 1, Double.parseDouble(value)); break;
                case 'S': statement.setString(index - 1, value); break;
                default: throw new IllegalArgumentException("unsupported parameter type");
            }
        }
    }

    public static void main(String[] args) throws Exception {
        if (args.length != 2) {
            System.err.println("Usage: JdbcBridge JDBC_URL DRIVER_CLASS (credentials via environment)");
            System.exit(2);
        }
        String user = System.getenv("AM_JDBC_USER");
        String password = System.getenv("AM_JDBC_PASSWORD");
        if (user == null || password == null) {
            System.err.println("AM_JDBC_USER and AM_JDBC_PASSWORD are required");
            System.exit(2);
        }
        if (!"auto".equals(args[1])) Class.forName(args[1]);
        DriverManager.getDriver(args[0]);
        DriverManager.setLoginTimeout(12);
        try (Connection connection = DriverManager.getConnection(args[0], user, password);
             BufferedReader input = new BufferedReader(new InputStreamReader(System.in, StandardCharsets.UTF_8))) {
            connection.setAutoCommit(true);
            System.out.println("READY");
            System.out.flush();
            String line;
            while ((line = input.readLine()) != null) {
                if (line.equals("X")) break;
                if (line.equals("B") || line.equals("C") || line.equals("R")) {
                    try {
                        if (line.equals("B")) connection.setAutoCommit(false);
                        if (line.equals("C")) { connection.commit(); connection.setAutoCommit(true); }
                        if (line.equals("R")) { connection.rollback(); connection.setAutoCommit(true); }
                        System.out.println("OK\t0");
                    } catch (Exception error) {
                        System.out.println("ERR\t" + encode(error.getClass().getSimpleName() + ": " + error.getMessage()));
                    }
                    System.out.flush();
                    continue;
                }
                String[] fields = line.split("\\t", -1);
                try {
                    if (fields.length < 2) throw new IllegalArgumentException("incomplete request");
                    String sql = decode(fields[1]);
                    try (PreparedStatement statement = connection.prepareStatement(sql)) {
                        bind(statement, fields);
                        if (fields[0].equals("E")) {
                            System.out.println("OK\t" + statement.executeUpdate());
                        } else if (fields[0].equals("Q")) {
                            try (ResultSet rows = statement.executeQuery()) {
                                ResultSetMetaData metadata = rows.getMetaData();
                                int columns = metadata.getColumnCount();
                                while (rows.next()) {
                                    StringBuilder output = new StringBuilder("ROW");
                                    for (int column = 1; column <= columns; column++) {
                                        Object value = rows.getObject(column);
                                        output.append('\t').append(value == null ? "N:" : "S:" + encode(value.toString()));
                                    }
                                    System.out.println(output);
                                }
                                System.out.println("END");
                            }
                        } else {
                            throw new IllegalArgumentException("unknown operation");
                        }
                    }
                } catch (Exception error) {
                    System.out.println("ERR\t" + encode(error.getClass().getSimpleName() + ": " + error.getMessage()));
                }
                System.out.flush();
            }
        }
    }
}

import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.PreparedStatement;
import java.sql.ResultSet;

/** Direct Java/JDBC example for the SQL control plane. */
public final class AgentMemorySqlExample {
    public static void main(String[] args) throws Exception {
        if (args.length != 2) {
            System.err.println("Usage: AgentMemorySqlExample JDBC_URL DRIVER_CLASS");
            System.exit(2);
        }
        String user = System.getenv("RAPIDS_JDBC_USER");
        String password = System.getenv("RAPIDS_JDBC_PASSWORD");
        if (user == null || password == null) throw new IllegalStateException("database credentials missing");
        Class.forName(args[1]);
        try (Connection connection = DriverManager.getConnection(args[0], user, password)) {
            String sql = "SELECT memory_id,memory_type,content_path,vector_path,token_count " +
                         "FROM am_memory_item WHERE tenant_id=? AND user_id=? AND agent_id=? " +
                         "AND memory_space_id=? AND status='COMMITTED' ORDER BY priority ASC,created_at_ns DESC";
            try (PreparedStatement statement = connection.prepareStatement(sql)) {
                statement.setString(1, "tenant-a");
                statement.setString(2, "user-001");
                statement.setString(3, "assistant");
                statement.setString(4, "personal");
                try (ResultSet rows = statement.executeQuery()) {
                    while (rows.next()) {
                        System.out.printf("%s\t%s\t%s\t%s\t%d%n", rows.getString(1), rows.getString(2),
                                          rows.getString(3), rows.getString(4), rows.getInt(5));
                    }
                }
            }
        }
    }
}

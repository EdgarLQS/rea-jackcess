import io.github.spannm.jackcess.Database;
import io.github.spannm.jackcess.DatabaseBuilder;
import io.github.spannm.jackcess.Table;

import java.nio.file.Paths;

/** Verifies that Jackcess 5.2.0 discovers tables after C++ extends the MSysObjects data pages. */
public final class JackcessCatalogGrowthCheck {
    private JackcessCatalogGrowthCheck() {}

    public static void main(String[] args) throws Exception {
        if (args.length != 2) {
            throw new IllegalArgumentException(
                "Usage: JackcessCatalogGrowthCheck <database.mdb> <added-table-count>");
        }
        int tableCount = Integer.parseInt(args[1]);
        try (Database database = new DatabaseBuilder().withPath(Paths.get(args[0]))
                .withReadOnly(true).open()) {
            for (int index = 0; index < tableCount; ++index) {
                String name = "CatalogGrowth" + index;
                Table table = database.getTable(name);
                if (table == null || table.getRowCount() != 0) {
                    throw new AssertionError("Jackcess did not find the expected empty table " + name);
                }
            }
        }
        System.out.println("Jackcess 5.2.0 found all " + tableCount + " tables after MSysObjects page growth");
    }
}

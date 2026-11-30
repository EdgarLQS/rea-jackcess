import io.github.spannm.jackcess.Cursor;
import io.github.spannm.jackcess.CursorBuilder;
import io.github.spannm.jackcess.Database;
import io.github.spannm.jackcess.DatabaseBuilder;
import io.github.spannm.jackcess.Row;
import io.github.spannm.jackcess.Table;

import java.nio.file.Paths;

/** Verifies that Jackcess 5.2.0 can traverse a C++ index after node merging and root collapse. */
public final class JackcessIndexNodeMergeCheck {
    private JackcessIndexNodeMergeCheck() {}

    public static void main(String[] args) throws Exception {
        if (args.length != 1) {
            throw new IllegalArgumentException(
                "Usage: JackcessIndexNodeMergeCheck <database.mdb>");
        }

        try (Database database = new DatabaseBuilder().withPath(Paths.get(args[0]))
                .withReadOnly(true).open()) {
            Table table = database.getTable("NodeMerge");
            if (table == null || table.getRowCount() != 6) {
                throw new AssertionError("Jackcess did not find the expected six-row table");
            }
            Cursor cursor = new CursorBuilder(table).withIndexByName("ByLongKey").toCursor();
            int expectedId = 400;
            Row row;
            while ((row = cursor.getNextRow()) != null) {
                int id = ((Number) row.get("Id")).intValue();
                String key = (String) row.get("Key");
                String prefix = String.format("%06d", expectedId);
                if (id != expectedId || key == null || !key.startsWith(prefix)
                        || key.length() != 240) {
                    throw new AssertionError("Jackcess read an unexpected long-key entry for Id " + id);
                }
                expectedId += 400;
            }
            if (expectedId != 2800) {
                throw new AssertionError("Jackcess traversed " + ((expectedId - 400) / 400)
                    + " index entries instead of 6");
            }
        }

        System.out.println("Jackcess 5.2.0 traversed the merged long-key index in order");
    }
}

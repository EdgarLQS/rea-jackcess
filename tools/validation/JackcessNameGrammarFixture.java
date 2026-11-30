import io.github.spannm.jackcess.*;
import java.io.*;
import java.nio.file.*;
import java.util.*;

/**
 * Writes a Jet4 V2000/V2003 database with tables whose names exercise the catalog name grammar.
 *
 * <p>Usage: Orphan <database.mdb> <V2000|V2003>
 */
public final class Orphan {
    private Orphan() {}

    private static final String[] TABLES = {"Plain", "F_FDD0", "xµ", "xμ", "Drop"};

    // The fixed 5.2.0 JAR returns rows only when the new map carries a ROWID entry; tables with an
    // invisible complex-value column also need a value for it on every row.
    private static void writeRow(Table table, Map<String, Object> values) throws IOException {
        Integer complexId = 1;
        HashMap<String, Object> row = new HashMap<>(values);
        row.put("ROWID", (RowId) null);
        for (Column column : table.getColumns()) {
            if (!row.containsKey(column.getName()) && column.getType() == DataType.COMPLEX_TYPE) {
                row.put(column.getName(), complexId);
            }
        }
        table.addRowFromMap(row);
    }

    private static void createTables(Path path, String format) throws IOException {
        try (Database db = new DatabaseBuilder().withPath(path)
                .withFileFormat(Database.FileFormat.valueOf(format)).create()) {
            new TableBuilder("Plain")
                .addColumn(new ColumnBuilder("Id", DataType.LONG))
                .addColumn(new ColumnBuilder("Text", DataType.TEXT))
                .withPrimaryKey("Id")
                .toTable(db);
            new TableBuilder("F_FDD0")
                .addColumn(new ColumnBuilder("Id", DataType.LONG))
                .withPrimaryKey("Id")
                .toTable(db);
            new TableBuilder("xµ")
                .addColumn(new ColumnBuilder("Id", DataType.LONG))
                .withPrimaryKey("Id")
                .toTable(db);
            // xμ collides with xµ after case folding, so the fixed JAR refuses the name;
            // the old id template being renamed to it restores the merged-name state.
            try {
                new TableBuilder("xμ")
                    .addColumn(new ColumnBuilder("Id", DataType.LONG))
                    .toTable(db);
                System.out.println("xμ was accepted by this Jackcess build");
            } catch (IllegalArgumentException _ex) {
                System.out.println("xμ rejected (case-folded name collision), as expected");
            }
            new TableBuilder("Drop")
                .addColumn(new ColumnBuilder("Id", DataType.LONG))
                .toTable(db);
        }
    }

    private static void writeRowsAndDemote(Path path, String format) throws IOException {
        try (Database db = new DatabaseBuilder().withPath(path)
                .withFileFormat(Database.FileFormat.valueOf(format)).withReadOnly(false).open()) {
            for (int index = 0; index < TABLES.length; index++) {
                if ("xμ".equals(TABLES[index]) && db.getTable(TABLES[index]) == null) {
                    // Folded alias of xµ: the same table and its rows.
                    writeRow(db.getTable("xµ"), Map.of("Id", 3));
                    continue;
                }
                writeRow(db.getTable(TABLES[index]), Map.of("Id", index + 1, "Text", "t"));
            }
            // Demote F_FDD0: its Type=1 entry is renamed so the catalog no longer lists that name
            // while the definition page itself stays readable as "Hidden" in the old id slot.
            for (Row row : db.getSystemTable("MSysObjects")) {
                if (((Number) row.get("Type")).intValue() == 1 && "F_FDD0".equals(row.get("Name"))) {
                    Map<String, Object> copy = new LinkedHashMap<>();
                    for (Column column : db.getSystemTable("MSysObjects").getColumns()) {
                        copy.put(column.getName(), row.get(column.getName()));
                    }
                    db.getSystemTable("MSysObjects").deleteRow(row);
                    copy.put("Name", "Hidden");
                    writeRow(db.getSystemTable("MSysObjects"), copy);
                    System.out.println("demoted F_FDD0: definition page " + row.get("Id")
                        + ", new catalog row " + row.getId());
                }
            }
        }
    }

    private static void report(Path path) throws IOException {
        try (Database db = new DatabaseBuilder().withPath(path).open()) {
            System.out.println("user tables " + db.getTableNames());
            for (String name : TABLES) {
                Table table = db.getTable(name);
                System.out.println(name + " -> " + (table == null ? "null" : table.getRowCount() + " rows"));
            }
        }
    }

    public static void main(String[] args) throws Exception {
        Path path = Paths.get(args[0]);
        String format = args.length > 1 ? args[1] : "V2000";
        Files.deleteIfExists(path);
        createTables(path, format);
        writeRowsAndDemote(path, format);
        report(path);
    }
}

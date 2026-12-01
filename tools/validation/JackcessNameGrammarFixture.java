import io.github.spannm.jackcess.*;
import java.io.*;
import java.nio.file.*;
import java.util.*;

/**
 * Writes a Jet4 V2000/V2003 database with tables whose names exercise the catalog name grammar.
 *
 * <p>Usage: JackcessNameGrammarFixture <database.mdb> <V2000|V2003>
 */
public final class JackcessNameGrammarFixture {
    private JackcessNameGrammarFixture() {}

    private static final String[] TABLES = {"Plain", "F_FDD0", "F_FFFE", "xµ", "Drop"};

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
            new TableBuilder("F_FFFE")
                .addColumn(new ColumnBuilder("Id", DataType.LONG))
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

    private static Map<String, Object> copyRow(Table table, Row row) {
        Map<String, Object> copy = new LinkedHashMap<>();
        for (Column column : table.getColumns()) {
            copy.put(column.getName(), row.get(column.getName()));
        }
        return copy;
    }

    private static void writeRowsAndRenameCatalogRows(Path path, String format) throws IOException {
        try (Database db = new DatabaseBuilder().withPath(path)
                .withFileFormat(Database.FileFormat.valueOf(format)).withReadOnly(false).open()) {
            writeRow(db.getTable("Plain"), Map.of("Id", 1, "Text", "t"));
            writeRow(db.getTable("F_FDD0"), Map.of("Id", 3));
            writeRow(db.getTable("F_FDD0"), Map.of("Id", 4));
            writeRow(db.getTable("F_FFFE"), Map.of("Id", 2));
            writeRow(db.getTable("xµ"), Map.of("Id", 3));
            writeRow(db.getTable("xµ"), Map.of("Id", 4));
            writeRow(db.getTable("Drop"), Map.of("Id", 5));

            Table objects = db.getSystemTable("MSysObjects");
            List<Row> rowSnapshot = new ArrayList<>();
            for (Row row : objects) {
                rowSnapshot.add(row);
            }

            List<Row> rowsToReplace = new ArrayList<>();
            List<Map<String, Object>> replacements = new ArrayList<>();
            for (Row row : rowSnapshot) {
                if (((Number) row.get("Type")).intValue() != 1) {
                    continue;
                }
                String name = (String) row.get("Name");
                if ("F_FDD0".equals(name) || "F_FFFE".equals(name)) {
                    Map<String, Object> copy = copyRow(objects, row);
                    if ("F_FDD0".equals(name)) {
                        copy.put("Name", "xμ");
                    } else {
                        copy.put("Name", "Hidden");
                        copy.put("Flags", ((Number) copy.get("Flags")).intValue() | 0x08);
                    }
                    rowsToReplace.add(row);
                    replacements.add(copy);
                }
            }
            for (int index = 0; index < rowsToReplace.size(); ++index) {
                objects.deleteRow(rowsToReplace.get(index));
                writeRow(objects, replacements.get(index));
            }
        }
    }

    private static void report(Path path) throws IOException {
        try (Database db = new DatabaseBuilder().withPath(path).open()) {
            System.out.println("user tables " + db.getTableNames());
            for (String name : new String[] {"Plain", "xµ", "xμ", "Drop", "Hidden"}) {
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
        writeRowsAndRenameCatalogRows(path, format);
        report(path);
    }
}

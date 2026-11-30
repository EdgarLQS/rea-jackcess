import io.github.spannm.jackcess.*;
import java.io.*;
import java.nio.file.*;
import java.util.*;

/**
 * Builds an ACE V2016 database whose table names differ only in case, compatibility mappings or
 * case-folded suffixes, pasted the way Access accepts them in another locale. Tables created through
 * the fixed Jackcess hit its case-insensitive new-name check first; names pasted into the catalog
 * by renaming an existing entry are accepted.
 *
 * <p>Usage: JackcessAceNameGrammarFixture <source.accdb> <target.accdb> <EscapedName>...
 */
public final class JackcessAceNameGrammarFixture {
    private JackcessAceNameGrammarFixture() {}

    private static String unescape(String text) {
        StringBuilder builder = new StringBuilder();
        for (int index = 0; index < text.length(); index++) {
            char unit = text.charAt(index);
            if (unit == '\\' && index + 5 < text.length() && text.charAt(index + 1) == 'u') {
                builder.append((char) Integer.parseInt(text.substring(index + 2, index + 6), 16));
                index += 5;
            } else {
                builder.append(unit);
            }
        }
        return builder.toString();
    }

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

    public static void main(String[] args) throws Exception {
        Path source = Paths.get(args[0]);
        Path target = Paths.get(args[1]);
        Files.deleteIfExists(target);
        try (Database src = new DatabaseBuilder().withPath(source).open()) {
            // Start from the ordinary template table of the odds-name fixture.
            Table template = src.getTable("xμ");
            Map<String, Object> templateRow = new HashMap<>();
            for (Column column : template.getColumns()) {
                if (column.getType() != DataType.COMPLEX_TYPE) {
                    templateRow.put(column.getName(), null);
                }
            }
            try (Database dst = new DatabaseBuilder().withPath(target)
                    .withFileFormat(Database.FileFormat.V2016).create()) {
                for (int index = 2; index < args.length; index++) {
                    String name = unescape(args[index]);
                    Table table = new TableBuilder(name)
                        .addColumn(new ColumnBuilder("Id", DataType.LONG))
                        .withPrimaryKey("Id")
                        .toTable(dst);
                    writeRow(table, Map.of("Id", index));
                }
            }
            // The cloned template table pins the exact columns the ACE template in this file has.
            if (template.getColumns().size() != 1) {
                throw new IllegalStateException("unexpected template shape");
            }
        }
    }
}

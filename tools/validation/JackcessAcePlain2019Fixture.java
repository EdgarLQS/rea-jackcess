import io.github.spannm.jackcess.ColumnBuilder;
import io.github.spannm.jackcess.DataType;
import io.github.spannm.jackcess.Database;
import io.github.spannm.jackcess.DatabaseBuilder;
import io.github.spannm.jackcess.Table;
import io.github.spannm.jackcess.TableBuilder;

import java.io.File;
import java.math.BigDecimal;

/**
 * Creates an ACE V2019 fixture with a single ordinary table (no complex, calculated, or extended
 * date columns) for the ACE row-editing tests.
 *
 * <p>The other V2019 fixture covers EXT_DATE_TIME, which the writer rejects table-wide, so this
 * sample isolates the ordinary scalar/TEXT/MONEY/LONG LONG path.
 */
public final class JackcessAcePlain2019Fixture {

    private JackcessAcePlain2019Fixture() {
    }

    public static void main(String[] args) throws Exception {
        if (args.length != 1) {
            System.err.println("usage: JackcessAcePlain2019Fixture <output.accdb>");
            System.exit(2);
        }
        Database db = new DatabaseBuilder(new File(args[0]))
            .withFileFormat(Database.FileFormat.V2019)
            .create();
        Table table = new TableBuilder("Plain")
            .addColumn(new ColumnBuilder("Id", DataType.LONG))
            .addColumn(new ColumnBuilder("Note", DataType.TEXT).withLengthInUnits(40))
            .addColumn(new ColumnBuilder("Amount", DataType.MONEY))
            .addColumn(new ColumnBuilder("Big", DataType.BIG_INT))
            .withPrimaryKey("Id")
            .toTable(db);
        table.addRow(1, "alpha", new BigDecimal("1.5000"), 1234567890123L);
        table.addRow(2, "beta", new BigDecimal("2.2500"), -7L);
        db.close();
    }
}

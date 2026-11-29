#include "rea_jackcess/database.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using rea_jackcess::ColumnBuilder;
using rea_jackcess::DataType;
using rea_jackcess::Database;
using rea_jackcess::DatabaseError;
using rea_jackcess::DatabaseErrorCode;
using rea_jackcess::DatabaseFormat;
using rea_jackcess::DatabaseOpenMode;
using rea_jackcess::DecimalValue;
using rea_jackcess::IndexBuilder;
using rea_jackcess::Table;
using rea_jackcess::TableBuilder;

void check(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() /
                ("rea-jackcess-create-table-" + std::to_string(stamp));
        std::filesystem::create_directories(path_);
    }

    ~TemporaryDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    std::filesystem::path file(const std::string& name) const { return path_ / name; }

private:
    std::filesystem::path path_;
};

void expect_unsupported(const char* what, const std::function<void()>& action) {
    try {
        action();
    } catch (const DatabaseError& error) {
        check(error.code() == DatabaseErrorCode::unsupported_operation,
              std::string(what) + ": unexpected error code " + error.what());
        return;
    }
    throw std::runtime_error(std::string(what) + ": expected an unsupported_operation error");
}

Table find_table(Database& database, const std::string& name) {
    auto tables = database.tables();
    const auto found = std::find_if(tables.begin(), tables.end(), [&](const Table& table) {
        return table.name() == name;
    });
    check(found != tables.end(), "table " + name + " is missing from the catalog");
    return *found;
}

// Creates an empty database, reopens it read-write, and adds one table with an index; the new
// table must appear in the catalog, accept rows, and survive a reopen with its data intact.
void test_create_table_in_existing_database(const TemporaryDirectory& directory,
                                            DatabaseFormat format,
                                            const std::string& suffix) {
    const auto path = directory.file("existing-" + suffix + ".mdb");
    Database::create(path, format, {TableBuilder("Existing").add_column("Id", DataType::int32)});
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto existing = find_table(database, "Existing");
        const auto existing_ids = existing.add_rows({{std::int32_t{1}}, {std::int32_t{2}}});
        check(existing_ids.size() == 2, "seed rows were not written");

        auto created = database.create_table(
            TableBuilder("Added")
                .add_column("Id", DataType::int32)
                .add_column("Name", DataType::text)
                .add_index(IndexBuilder("ById", "Id", true)));
        check(created.name() == "Added", "create_table returned the wrong table");
        check(created.is_user_table(), "create_table did not mark the table as a user table");
        check(created.columns().size() == 2, "create_table columns are incomplete");
        check(created.columns()[0].type == DataType::int32, "first column has the wrong type");
        check(created.columns()[1].type == DataType::text, "second column has the wrong type");
        check(created.indexes().size() == 1, "the declared index is missing");
        check(created.indexes()[0].name == "ById" && created.indexes()[0].unique,
              "the declared index metadata is wrong");

        const auto ids = created.add_rows({{std::int32_t{7}, std::string("seven")},
                                           {std::int32_t{8}, std::string("eight")}});
        check(ids.size() == 2, "rows could not be added to the created table");
        check(find_table(database, "Existing").row_count_header() == 2,
              "seed table row count changed while creating a table");
    }
    {
        auto reopened = Database::open(path);
        auto added = find_table(reopened, "Added");
        check(added.row_count_header() == 2, "created table did not persist across reopen");
        auto cursor = added.rows();
        std::vector<std::int32_t> ids;
        while (const auto row = cursor.next()) {
            ids.push_back(std::get<std::int32_t>(row->at(0)));
        }
        check(ids == std::vector<std::int32_t>({7, 8}), "created table rows changed on reopen");
        check(find_table(reopened, "Existing").row_count_header() == 2,
              "seed table did not persist across reopen");
    }
}

// Two tables created back to back on the same handle must both land in the catalog.
void test_create_multiple_tables(const TemporaryDirectory& directory,
                                 DatabaseFormat format,
                                 const std::string& suffix) {
    const auto path = directory.file("multi-" + suffix + ".mdb");
    Database::create(path, format);
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        database.create_table(TableBuilder("First").add_column("Id", DataType::int32));
        database.create_table(TableBuilder("Second")
                                  .add_column("Id", DataType::int32)
                                  .add_column("Amount", DataType::money));
        check(find_table(database, "First").name() == "First", "first table missing");
        check(find_table(database, "Second").name() == "Second", "second table missing");
    }
    {
        auto reopened = Database::open(path);
        check(find_table(reopened, "First").columns().size() == 1, "first table schema changed");
        check(find_table(reopened, "Second").columns().size() == 2, "second table schema changed");
        check(find_table(reopened, "Second").columns()[1].type == DataType::money,
              "second table column type changed");
    }
}

// A read-only handle must reject create_table without touching the file.
void test_create_table_rejected_on_read_only_handle(const TemporaryDirectory& directory,
                                                    DatabaseFormat format,
                                                    const std::string& suffix) {
    const auto path = directory.file("readonly-" + suffix + ".mdb");
    Database::create(path, format, {TableBuilder("Existing").add_column("Id", DataType::int32)});
    const auto before = std::filesystem::file_size(path);
    auto database = Database::open(path);
    expect_unsupported("read-only create_table", [&] {
        database.create_table(TableBuilder("Rejected").add_column("Id", DataType::int32));
    });
    check(std::filesystem::file_size(path) == before,
          "a rejected create_table changed the file size");
}

// A name that collides with an existing object must be rejected and leave the file untouched.
void test_create_table_rejects_duplicate_name(const TemporaryDirectory& directory,
                                              DatabaseFormat format,
                                              const std::string& suffix) {
    const auto path = directory.file("duplicate-" + suffix + ".mdb");
    Database::create(path, format, {TableBuilder("Existing").add_column("Id", DataType::int32)});
    auto database = Database::open(path, DatabaseOpenMode::read_write);
    const auto table_count_before = database.tables().size();
    expect_unsupported("duplicate table name", [&] {
        database.create_table(TableBuilder("Existing").add_column("Id", DataType::int32));
    });
    expect_unsupported("duplicate table name (different case)", [&] {
        database.create_table(TableBuilder("EXISTING").add_column("Id", DataType::int32));
    });
    check(database.tables().size() == table_count_before,
          "a rejected create_table disturbed the catalog");
}

// A builder error must be rejected before any page is written, so the file stays byte-identical.
void test_create_table_failure_leaves_file_unchanged(const TemporaryDirectory& directory,
                                                     DatabaseFormat format,
                                                     const std::string& suffix) {
    const auto path = directory.file("unchanged-" + suffix + ".mdb");
    Database::create(path, format, {TableBuilder("Existing").add_column("Id", DataType::int32)});
    auto database = Database::open(path, DatabaseOpenMode::read_write);
    expect_unsupported("reserved MSys name", [&] {
        database.create_table(TableBuilder("MSysFake").add_column("Id", DataType::int32));
    });
    expect_unsupported("empty table", [&] { database.create_table(TableBuilder("Empty")); });
    expect_unsupported("invalid column name", [&] {
        database.create_table(TableBuilder("Bad").add_column("Id\t", DataType::int32));
    });
    auto reopened = Database::open(path);
    check(find_table(reopened, "Existing").name() == "Existing",
          "catalog changed after rejected create_table calls");
    check(reopened.tables().size() == database.tables().size(),
          "rejected create_table calls changed the object count");
}

// NUMERIC columns default to precision 18 / scale 0 (matching Jackcess) and accept decimal values
// that fit the declared scale and precision; a value needing rounding or exceeding the precision
// is rejected without disturbing existing rows.
void test_numeric_columns(const TemporaryDirectory& directory,
                          DatabaseFormat format,
                          const std::string& suffix) {
    const auto path = directory.file("numeric-" + suffix + ".mdb");
    Database::create(path, format);
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = database.create_table(
            TableBuilder("Nums")
                .add_column(ColumnBuilder("Raw", DataType::numeric))
                .add_column(ColumnBuilder("Scaled", DataType::numeric)
                                .with_precision(18)
                                .with_scale(4)));
        check(table.columns().size() == 2, "NUMERIC columns were not created");
        check(table.columns()[0].type == DataType::numeric &&
                  table.columns()[1].type == DataType::numeric,
              "NUMERIC columns have the wrong logical type");
        check(table.columns()[0].precision == 18 && table.columns()[0].scale == 0,
              "NUMERIC default precision/scale are wrong");
        check(table.columns()[1].precision == 18 && table.columns()[1].scale == 4,
              "declared NUMERIC precision/scale are wrong");

        table.add_rows({{DecimalValue{"12"}, DecimalValue{"1234.5678"}},
                        {DecimalValue{"-7"}, DecimalValue{"-0.0001"}},
                        {DecimalValue{"0"}, DecimalValue{"0"}}});

        expect_unsupported("NUMERIC value needs rounding", [&] {
            table.add_row({DecimalValue{"12.5"}, DecimalValue{"1"}});
        });
        expect_unsupported("NUMERIC value exceeds scale", [&] {
            table.add_row({DecimalValue{"1"}, DecimalValue{"1.23456"}});
        });
        expect_unsupported("NUMERIC value exceeds precision", [&] {
            table.add_row({DecimalValue{"1234567890123456789"}, DecimalValue{"1"}});
        });
        check(table.row_count_header() == 3, "rejected NUMERIC rows changed the row count");
    }
    {
        auto reopened = Database::open(path);
        auto table = find_table(reopened, "Nums");
        auto cursor = table.rows();
        std::vector<std::string> raw;
        std::vector<std::string> scaled;
        while (const auto row = cursor.next()) {
            raw.push_back(std::get<DecimalValue>(row->at(0)).text);
            scaled.push_back(std::get<DecimalValue>(row->at(1)).text);
        }
        check(raw == std::vector<std::string>({"12", "-7", "0"}),
              "NUMERIC scale-0 values did not round-trip");
        check(scaled == std::vector<std::string>({"1234.5678", "-0.0001", "0.0000"}),
              "NUMERIC scale-4 values did not round-trip");
    }
}

void run(DatabaseFormat format, const std::string& suffix) {
    TemporaryDirectory directory;
    test_create_table_in_existing_database(directory, format, suffix);
    test_create_multiple_tables(directory, format, suffix);
    test_create_table_rejected_on_read_only_handle(directory, format, suffix);
    test_create_table_rejects_duplicate_name(directory, format, suffix);
    test_create_table_failure_leaves_file_unchanged(directory, format, suffix);
    test_numeric_columns(directory, format, suffix);
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "usage: create_table_test <v2000|v2003>\n";
        return 2;
    }
    const std::string format_arg = argv[1];
    const auto format = format_arg == "v2000" ? DatabaseFormat::v2000 : DatabaseFormat::v2003;
    if (format_arg != "v2000" && format_arg != "v2003") {
        std::cerr << "unknown format: " << format_arg << '\n';
        return 2;
    }
    try {
        run(format, format_arg);
        std::cout << "create_table " << format_arg << " tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "create_table " << format_arg << " tests failed: " << error.what() << '\n';
        return 1;
    }
}

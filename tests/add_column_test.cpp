// Exercises Table::add_column against tables created by this library. It follows Jackcess
// TableUpdater.addColumn semantics: the definition grows and existing rows are not rewritten, so
// they read the new column as NULL.

#include "rea_jackcess/database.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace {

using rea_jackcess::BlobValue;
using rea_jackcess::ColumnBuilder;
using rea_jackcess::Database;
using rea_jackcess::DatabaseError;
using rea_jackcess::DatabaseErrorCode;
using rea_jackcess::DatabaseFormat;
using rea_jackcess::DatabaseOpenMode;
using rea_jackcess::DataType;
using rea_jackcess::MemoValue;
using rea_jackcess::Table;
using rea_jackcess::TableBuilder;
using rea_jackcess::Value;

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
                ("rea-jackcess-add-column-" + std::to_string(stamp));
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

bool is_null(const Value& value) {
    return std::holds_alternative<std::monostate>(value);
}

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
    const auto found = std::find_if(tables.begin(), tables.end(),
                                    [&](const Table& table) { return table.name() == name; });
    if (found == tables.end()) {
        throw std::runtime_error("table not found: " + name);
    }
    return *found;
}

void test_add_fixed_column_with_existing_rows(const std::filesystem::path& path,
                                              DatabaseFormat format) {
    std::filesystem::remove(path);
    Database::create(path, format,
                     {TableBuilder("Items").add_column("Id", DataType::int32).add_column(
                         "Name", DataType::text)});
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Items");
        table.add_row({std::int32_t{1}, std::string("one")});
        table.add_row({std::int32_t{2}, std::string("two")});

        table.add_column(ColumnBuilder("Qty", DataType::int32));
        check(table.columns().size() == 3, "add_column did not grow the column list");
        check(table.columns().back().name == "Qty" && table.columns().back().type == DataType::int32,
              "the added Qty column has the wrong shape");
        check(table.columns().at(0).name == "Id" && table.columns().at(1).name == "Name",
              "add_column disturbed the existing columns");

        // Existing rows are not rewritten: the new fixed column reads as NULL.
        std::vector<std::int32_t> ids;
        auto cursor = table.rows();
        while (const auto row = cursor.next()) {
            check(is_null(row->at(2)), "an existing row did not read the new column as NULL");
            ids.push_back(std::get<std::int32_t>(row->at(0)));
        }
        check(ids.size() == 2, "existing rows were lost after add_column");
    }
    // Rows written after the change must carry the new column.
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Items");
        check(table.columns().size() == 3, "the grown table lost columns on reopen");
        table.add_row({std::int32_t{3}, std::string("three"), std::int32_t{30}});
    }
    {
        auto database = Database::open(path);
        auto table = find_table(database, "Items");
        std::optional<std::int32_t> qty3;
        auto cursor = table.rows();
        while (const auto row = cursor.next()) {
            if (std::get<std::int32_t>(row->at(0)) == 3) {
                qty3 = std::get<std::int32_t>(row->at(2));
            }
        }
        check(qty3 && *qty3 == 30, "the row written after add_column lost its fixed value");
    }
}

void test_add_variable_column_with_existing_rows(const std::filesystem::path& path,
                                                 DatabaseFormat format) {
    std::filesystem::remove(path);
    Database::create(path, format, {TableBuilder("Notes").add_column("Key", DataType::int32)});
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Notes");
        table.add_row({std::int32_t{1}});
        table.add_row({std::int32_t{2}});

        table.add_column(ColumnBuilder("Body", DataType::text));
        check(table.columns().size() == 2, "add_column did not append the TEXT column");
        auto cursor = table.rows();
        while (const auto row = cursor.next()) {
            check(is_null(row->at(1)), "an existing row did not read the new TEXT column as NULL");
        }
        table.add_row({std::int32_t{3}, std::string("body")});
    }
    {
        auto database = Database::open(path);
        auto table = find_table(database, "Notes");
        std::optional<std::string> body3;
        auto cursor = table.rows();
        while (const auto row = cursor.next()) {
            if (std::get<std::int32_t>(row->at(0)) == 3) {
                body3 = std::get<std::string>(row->at(1));
            }
        }
        check(body3 && *body3 == "body", "the row written after add_column lost its TEXT value");
    }
}

void test_add_column_across_many_columns(const std::filesystem::path& path, DatabaseFormat format) {
    std::filesystem::remove(path);
    Database::create(path, format, {TableBuilder("Wide").add_column("C0", DataType::int32)});
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Wide");
        for (int index = 1; index < 20; ++index) {
            table.add_column(ColumnBuilder("C" + std::to_string(index), DataType::int32));
        }
        check(table.columns().size() == 20, "adding 19 columns did not reach 20 columns");
    }
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Wide");
        check(table.columns().size() == 20, "the 20-column table lost columns on reopen");
        std::vector<Value> row;
        for (int index = 0; index < 20; ++index) {
            row.push_back(std::int32_t{index});
        }
        table.add_row(row);
    }
    {
        auto database = Database::open(path);
        auto table = find_table(database, "Wide");
        auto cursor = table.rows();
        const auto row = cursor.next();
        check(row && row->size() == 20 && std::get<std::int32_t>(row->at(19)) == 19,
              "the wide row did not round-trip");
    }
}

void test_add_long_value_column(const std::filesystem::path& path, DatabaseFormat format) {
    std::filesystem::remove(path);
    Database::create(path, format, {TableBuilder("Lv").add_column("Id", DataType::int32)});
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Lv");
        table.add_row({std::int32_t{1}});
        table.add_column(ColumnBuilder("Note", DataType::memo));
        table.add_column(ColumnBuilder("Obj", DataType::ole));
        check(table.columns().size() == 3, "adding MEMO/OLE columns did not grow the table");
        // Existing rows read the new long-value columns as NULL.
        auto cursor = table.rows();
        while (const auto row = cursor.next()) {
            check(is_null(row->at(1)) && is_null(row->at(2)),
                  "an existing row did not read the new long-value columns as NULL");
        }
        table.add_row({std::int32_t{2}, MemoValue{"hello"}, BlobValue{std::vector<std::uint8_t>{1, 2, 3}}});
    }
    {
        auto database = Database::open(path);
        auto table = find_table(database, "Lv");
        std::optional<std::string> memo;
        const std::vector<std::uint8_t>* blob = nullptr;
        std::vector<std::uint8_t> blob_copy;
        auto cursor = table.rows();
        while (const auto row = cursor.next()) {
            if (std::get<std::int32_t>(row->at(0)) == 2) {
                memo = std::get<MemoValue>(row->at(1)).text;
                blob_copy = std::get<BlobValue>(row->at(2)).bytes;
                blob = &blob_copy;
            }
        }
        check(memo && *memo == "hello", "the MEMO value added after add_column did not round-trip");
        check(blob && *blob == std::vector<std::uint8_t>({1, 2, 3}),
              "the OLE value added after add_column did not round-trip");
    }
}

void test_rejections(const std::filesystem::path& path, DatabaseFormat format) {
    std::filesystem::remove(path);
    Database::create(path, format,
                     {TableBuilder("R")
                          .add_column(ColumnBuilder("Id", DataType::int32).with_auto_number())
                          .add_column("Note", DataType::text)});
    auto database = Database::open(path, DatabaseOpenMode::read_write);
    auto table = find_table(database, "R");
    expect_unsupported("duplicate column name", [&] {
        table.add_column(ColumnBuilder("note", DataType::int32));
    });
    expect_unsupported("invalid name", [&] {
        table.add_column(ColumnBuilder("bad-name", DataType::int32));
    });
    expect_unsupported("second AutoNumber", [&] {
        table.add_column(ColumnBuilder("Key", DataType::int32).with_auto_number());
    });
    check(table.columns().size() == 2, "a rejected add_column changed the column list");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3 || argc > 3) {
        std::cerr << "usage: add_column_test <v2000|v2003> <output-directory>\n";
        return 2;
    }
    try {
        const std::string profile = argv[1];
        std::filesystem::path directory = argv[2];
        std::filesystem::create_directories(directory);
        const std::filesystem::path base = directory / ("add-column-" + profile);
        if (profile == "v2000") {
            test_add_fixed_column_with_existing_rows(base.string() + "-fixed.mdb", DatabaseFormat::v2000);
            test_add_variable_column_with_existing_rows(base.string() + "-var.mdb", DatabaseFormat::v2000);
            test_add_column_across_many_columns(base.string() + "-wide.mdb", DatabaseFormat::v2000);
            test_add_long_value_column(base.string() + "-lv.mdb", DatabaseFormat::v2000);
            test_rejections(base.string() + "-reject.mdb", DatabaseFormat::v2000);
        } else if (profile == "v2003") {
            test_add_fixed_column_with_existing_rows(base.string() + "-fixed.mdb", DatabaseFormat::v2003);
            test_add_variable_column_with_existing_rows(base.string() + "-var.mdb", DatabaseFormat::v2003);
            test_add_column_across_many_columns(base.string() + "-wide.mdb", DatabaseFormat::v2003);
            test_add_long_value_column(base.string() + "-lv.mdb", DatabaseFormat::v2003);
            test_rejections(base.string() + "-reject.mdb", DatabaseFormat::v2003);
        } else {
            std::cerr << "unknown profile " << profile << '\n';
            return 2;
        }
        std::cout << "add_column (" << profile << ") tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "add_column tests failed: " << error.what() << '\n';
        return 1;
    }
}

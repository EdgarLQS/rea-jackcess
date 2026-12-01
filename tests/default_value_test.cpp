// Exercises literal default values with expression evaluation: text concatenation with `&`
// (Jackcess defaultValue with setEvaluateExpressions), plus literal numeric defaults.

#include "rea_jackcess/database.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace {

using rea_jackcess::ColumnBuilder;
using rea_jackcess::Database;
using rea_jackcess::DatabaseFormat;
using rea_jackcess::DatabaseOpenMode;
using rea_jackcess::DataType;
using rea_jackcess::PropertyMapInfo;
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
                ("rea-jackcess-default-" + std::to_string(stamp));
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

Table find_table(Database& database, const std::string& name) {
    auto tables = database.tables();
    const auto found = std::find_if(tables.begin(), tables.end(),
                                    [&](const Table& table) { return table.name() == name; });
    if (found == tables.end()) {
        throw std::runtime_error("table not found: " + name);
    }
    return *found;
}

void set_column_default(Table& table, const std::string& column, const std::string& expression) {
    auto maps = table.property_maps();
    PropertyMapInfo* block = nullptr;
    for (auto& map : maps) {
        if (map.name == column) {
            block = &map;
        }
    }
    if (block == nullptr) {
        PropertyMapInfo created;
        created.name = column;
        created.type_code = 0x01;  // column property value list
        maps.push_back(std::move(created));
        block = &maps.back();
    }
    block->put("DefaultValue", expression);
    table.save_property_maps(maps);
}

void test_text_concat_default(const std::filesystem::path& path, DatabaseFormat format) {
    std::filesystem::remove(path);
    Database::create(path, format,
                     {TableBuilder("T")
                          .add_column(ColumnBuilder("Id", DataType::int32).with_auto_number())
                          .add_column("D", DataType::text)
                          .add_column("N", DataType::int32)});
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "T");
        set_column_default(table, "D", "=\"FOO \" & \"BAR\"");
        set_column_default(table, "N", "37");
    }
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "T");
        table.add_row({std::monostate{}, std::monostate{}, std::monostate{}});
        table.add_row({std::monostate{}, std::string("given"), std::monostate{}});
    }
    {
        auto database = Database::open(path);
        auto table = find_table(database, "T");
        std::vector<std::string> texts;
        std::vector<std::int32_t> numbers;
        auto cursor = table.rows();
        while (const auto row = cursor.next()) {
            texts.push_back(std::get<std::string>(row->at(1)));
            numbers.push_back(std::get<std::int32_t>(row->at(2)));
        }
        check(texts == std::vector<std::string>({"FOO BAR", "given"}),
              "the concatenated text default did not apply to the first row only");
        check(numbers == std::vector<std::int32_t>({37, 37}),
              "the numeric default did not apply to both rows");
    }
}

void test_expression_default(const std::filesystem::path& path, DatabaseFormat format) {
    std::filesystem::remove(path);
    Database::create(path, format,
                     {TableBuilder("E")
                          .add_column(ColumnBuilder("Id", DataType::int32).with_auto_number())
                          .add_column("A", DataType::int32)
                          .add_column("B", DataType::text)});
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "E");
        set_column_default(table, "A", "IIf(1 > 2, 10, 20) + 5");
        set_column_default(table, "B", "UCase(\"ab\") & Len(\"xyz\")");
        table.add_row({std::monostate{}, std::monostate{}, std::monostate{}});
    }
    auto database = Database::open(path);
    auto table = find_table(database, "E");
    auto cursor = table.rows();
    const auto row = cursor.next();
    check(row && std::get<std::int32_t>(row->at(1)) == 25, "the expression numeric default did not evaluate");
    check(row && std::get<std::string>(row->at(2)) == "AB3", "the expression text default did not evaluate");
}

void test_text_validation_rule(const std::filesystem::path& path, DatabaseFormat format) {
    std::filesystem::remove(path);
    Database::create(path, format,
                     {TableBuilder("V")
                          .add_column(ColumnBuilder("Id", DataType::int32).with_auto_number())
                          .add_column("N", DataType::text)});
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "V");
        auto maps = table.property_maps();
        PropertyMapInfo block;
        block.name = "N";
        block.type_code = 0x01;
        block.put("ValidationRule", std::string("<> \"\""));
        maps.push_back(std::move(block));
        table.save_property_maps(maps);
    }
    auto database = Database::open(path, DatabaseOpenMode::read_write);
    auto table = find_table(database, "V");
    table.add_row({std::monostate{}, std::string("ok")});
    bool rejected = false;
    try {
        table.add_row({std::monostate{}, std::string("")});
    } catch (const rea_jackcess::DatabaseError& error) {
        rejected = error.code() == rea_jackcess::DatabaseErrorCode::constraint_violation;
    }
    check(rejected, "the text validation rule did not reject an empty value");
}

void test_numeric_literal_default(const std::filesystem::path& path, DatabaseFormat format) {
    std::filesystem::remove(path);
    Database::create(path, format,
                     {TableBuilder("Q")
                          .add_column(ColumnBuilder("Id", DataType::int32).with_auto_number())
                          .add_column("F", DataType::float64)});
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Q");
        set_column_default(table, "F", "2.5");
        table.add_row({std::monostate{}, std::monostate{}});
    }
    auto database = Database::open(path);
    auto table = find_table(database, "Q");
    auto cursor = table.rows();
    const auto row = cursor.next();
    check(row && std::get<double>(row->at(1)) == 2.5, "the DOUBLE default did not apply");
}

}  // namespace

int main() {
    try {
        TemporaryDirectory directory;
        test_text_concat_default(directory.file("default-concat-v2000.mdb"), DatabaseFormat::v2000);
        test_text_concat_default(directory.file("default-concat-v2003.mdb"), DatabaseFormat::v2003);
        test_text_validation_rule(directory.file("default-rule-v2000.mdb"), DatabaseFormat::v2000);
        test_text_validation_rule(directory.file("default-rule-v2003.mdb"), DatabaseFormat::v2003);
        test_expression_default(directory.file("default-expr-v2000.mdb"), DatabaseFormat::v2000);
        test_expression_default(directory.file("default-expr-v2003.mdb"), DatabaseFormat::v2003);
        test_numeric_literal_default(directory.file("default-numeric-v2000.mdb"), DatabaseFormat::v2000);
        test_numeric_literal_default(directory.file("default-numeric-v2003.mdb"), DatabaseFormat::v2003);
        std::cout << "default value tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "default value tests failed: " << error.what() << '\n';
        return 1;
    }
}

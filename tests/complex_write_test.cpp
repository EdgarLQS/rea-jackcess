// Exercises Table::add_complex_value on an ACE multi-value column: the parent cell gets a foreign
// key and a flat-table row carries the item, which reads back after reopen.

#include "rea_jackcess/database.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace {

using rea_jackcess::Database;
using rea_jackcess::DatabaseError;
using rea_jackcess::DatabaseErrorCode;
using rea_jackcess::DatabaseOpenMode;
using rea_jackcess::MultiValueItem;
using rea_jackcess::RowCursor;
using rea_jackcess::Table;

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
                ("rea-jackcess-complex-write-" + std::to_string(stamp));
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

std::vector<std::string> multi_value_strings(Table& table, std::string_view column,
                                             rea_jackcess::RowId row_id) {
    std::vector<std::string> result;
    for (const auto& value : table.complex_values(column, row_id)) {
        if (const auto* item = std::get_if<MultiValueItem>(&value.value)) {
            if (const auto* text = std::get_if<std::string>(&item->value)) {
                result.push_back(*text);
            }
        }
    }
    return result;
}

void test_add_multi_value(const std::filesystem::path& source) {
    TemporaryDirectory directory;
    const auto path = directory.file("complex-write.accdb");
    std::filesystem::copy_file(source, path, std::filesystem::copy_options::overwrite_existing);
    std::string parent_value;
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        std::optional<Table> parent_handle;
        for (auto table : database.tables()) {
            if (table.name() == "Table1") {
                parent_handle = table;
            }
        }
        check(parent_handle.has_value(), "the sample has no Table1");
        auto& parent = *parent_handle;
        auto cursor = parent.rows();
        const auto row = cursor.next();
        check(row.has_value(), "the sample has no parent row");
        const auto before = multi_value_strings(parent, "multi-value-data", row->id());
        parent.add_complex_value("multi-value-data", row->id(), std::string("claude-value"));
        const auto after = multi_value_strings(parent, "multi-value-data", row->id());
        check(after.size() == before.size() + 1,
              "add_complex_value did not add exactly one multi-value item");

        // A second item on the same row reuses the existing foreign key.
        parent.add_complex_value("multi-value-data", row->id(), std::string("second"));
        check(multi_value_strings(parent, "multi-value-data", row->id()).size() == before.size() + 2,
              "the second multi-value item was not added");
        parent_value = std::to_string(row->id().page_number) + ":" + std::to_string(row->id().row_number);
    }
    {
        auto database = Database::open(path);
        std::optional<Table> parent_handle;
        for (auto table : database.tables()) {
            if (table.name() == "Table1") {
                parent_handle = table;
            }
        }
        check(parent_handle.has_value(), "the sample has no Table1");
        auto& parent = *parent_handle;
        auto cursor = parent.rows();
        const auto row = cursor.next();
        check(row.has_value(), "the parent row disappeared after reopen");
        const auto values = multi_value_strings(parent, "multi-value-data", row->id());
        const auto found = [&](const std::string& needle) {
            return std::find(values.begin(), values.end(), needle) != values.end();
        };
        check(found("claude-value") && found("second"),
              "the added multi-value items did not survive reopen");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: complex_write_test <complex-data.accdb>\n";
        return 2;
    }
    if (!std::filesystem::exists(argv[1])) {
        std::cout << "complex sample is missing: " << argv[1] << '\n';
        return 77;
    }
    try {
        test_add_multi_value(argv[1]);
        std::cout << "complex write tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "complex write tests failed: " << error.what() << '\n';
        return 1;
    }
}

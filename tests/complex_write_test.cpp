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
using rea_jackcess::AttachmentValue;
using rea_jackcess::VersionHistoryValue;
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

std::vector<AttachmentValue> attachments(Table& table, std::string_view column,
                                         rea_jackcess::RowId row_id) {
    std::vector<AttachmentValue> result;
    for (const auto& value : table.complex_values(column, row_id)) {
        if (const auto* item = std::get_if<AttachmentValue>(&value.value)) {
            result.push_back(*item);
        }
    }
    return result;
}

void test_add_attachment(const std::filesystem::path& source) {
    TemporaryDirectory directory;
    const auto path = directory.file("complex-attach.accdb");
    std::filesystem::copy_file(source, path, std::filesystem::copy_options::overwrite_existing);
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
        const auto before = attachments(parent, "attach-data", row->id()).size();
        parent.add_attachment("attach-data", row->id(), "poem.txt",
                              std::vector<std::uint8_t>{'h', 'e', 'l', 'l', 'o'});
        const auto after = attachments(parent, "attach-data", row->id());
        check(after.size() == before + 1, "add_attachment did not add one attachment");
    }
    {
        auto database = Database::open(path);
        std::optional<Table> parent_handle;
        for (auto table : database.tables()) {
            if (table.name() == "Table1") {
                parent_handle = table;
            }
        }
        auto cursor = parent_handle->rows();
        const auto row = cursor.next();
        bool found = false;
        for (const auto& att : attachments(*parent_handle, "attach-data", row->id())) {
            if (att.file_name == std::optional<std::string>{"poem.txt"} &&
                att.file_type == std::optional<std::string>{"txt"} && att.file_data &&
                *att.file_data == std::vector<std::uint8_t>({'h', 'e', 'l', 'l', 'o'})) {
                found = true;
            }
        }
        check(found, "the added attachment did not survive reopen with name/type/data");
    }
}

void test_add_version(const std::filesystem::path& source) {
    TemporaryDirectory directory;
    const auto path = directory.file("complex-version.accdb");
    std::filesystem::copy_file(source, path, std::filesystem::copy_options::overwrite_existing);
    const std::string column = "VersionHistory_F5F8918F-0A3F-4DA9-AE71-184EE5012880";
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        std::optional<Table> parent_handle;
        for (auto table : database.tables()) {
            if (table.name() == "Table1") {
                parent_handle = table;
            }
        }
        check(parent_handle.has_value(), "the sample has no Table1");
        auto cursor = parent_handle->rows();
        const auto row = cursor.next();
        const auto before = parent_handle->complex_values(column, row->id()).size();
        parent_handle->add_version(column, row->id(), std::string("rev-A"));
        check(parent_handle->complex_values(column, row->id()).size() == before + 1,
              "add_version did not add one version");
    }
    auto database = Database::open(path);
    std::optional<Table> parent_handle;
    for (auto table : database.tables()) {
        if (table.name() == "Table1") {
            parent_handle = table;
        }
    }
    auto cursor = parent_handle->rows();
    const auto row = cursor.next();
    bool found = false;
    for (const auto& value : parent_handle->complex_values(column, row->id())) {
        if (const auto* item = std::get_if<VersionHistoryValue>(&value.value)) {
            if (item->value == std::optional<std::string>{"rev-A"} && !std::holds_alternative<std::monostate>(item->modified_at)) {
                found = true;
            }
        }
    }
    check(found, "the added version did not survive reopen with its text and timestamp");
}

void test_plain_row_in_complex_table(const std::filesystem::path& source) {
    TemporaryDirectory directory;
    const auto path = directory.file("complex-plain-row.accdb");
    std::filesystem::copy_file(source, path, std::filesystem::copy_options::overwrite_existing);
    std::int32_t multi_key = 0;
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        std::optional<Table> parent_handle;
        for (auto table : database.tables()) {
            if (table.name() == "Table1") {
                parent_handle = table;
            }
        }
        const auto before = parent_handle->row_count_header();
        parent_handle->add_row({std::string("new-row"), std::monostate{}, std::monostate{},
                                std::monostate{}, std::monostate{}, std::monostate{}});
        check(parent_handle->row_count_header() == before + 1,
              "a plain row could not be inserted into a table with complex columns");
    }
    {
        auto database = Database::open(path);
        std::optional<Table> parent_handle;
        for (auto table : database.tables()) {
            if (table.name() == "Table1") {
                parent_handle = table;
            }
        }
        std::optional<rea_jackcess::RowId> new_row;
        auto cursor = parent_handle->rows();
        while (const auto row = cursor.next()) {
            if (std::get<std::string>(row->at(0)) == "new-row") {
                new_row = row->id();
                multi_key = std::get<std::int32_t>(row->at(4));
            }
        }
        check(new_row.has_value(), "the new plain row did not survive reopen");
        check(multi_key > 0, "the complex column did not receive a generated foreign key");
    }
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
        test_add_attachment(argv[1]);
        test_add_version(argv[1]);
        test_plain_row_in_complex_table(argv[1]);
        std::cout << "complex write tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "complex write tests failed: " << error.what() << '\n';
        return 1;
    }
}

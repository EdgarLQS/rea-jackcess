// Creates ACE V2016/V2019 databases from scratch via Database::create (pinned Jackcess templates),
// then exercises table creation, row writes and reopen.

#include "rea_jackcess/database.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace {

using rea_jackcess::ColumnBuilder;
using rea_jackcess::Database;
using rea_jackcess::DatabaseError;
using rea_jackcess::DatabaseErrorCode;
using rea_jackcess::DatabaseFormat;
using rea_jackcess::DatabaseOpenMode;
using rea_jackcess::DataType;
using rea_jackcess::FileFormat;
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
                ("rea-jackcess-ace-create-" + std::to_string(stamp));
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

void test_create_ace(const std::filesystem::path& path, DatabaseFormat format, FileFormat expected) {
    std::filesystem::remove(path);
    {
        auto database = Database::create(
            path, format,
            {TableBuilder("Made")
                 .add_column(ColumnBuilder("Id", DataType::int32).with_auto_number())
                 .add_column("Name", DataType::text)
                 .add_column(ColumnBuilder("Big", DataType::int64))});
        check(database.file_format() == expected, "the created ACE database has the wrong format");
    }
    {
        auto opened = Database::open(path);
        check(opened.file_format() == expected, "the reopened ACE database changed format");
        auto table = find_table(opened, "Made");
        check(table.columns().size() == 3 && table.columns()[2].type == DataType::int64,
              "the ACE create_table result lost its columns");
    }
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Made");
        table.add_row({std::monostate{}, std::string("hi"), std::int64_t{42}});
        table.add_row({std::monostate{}, std::string("yo"), std::int64_t{-7}});
    }
    {
        auto database = Database::open(path);
        auto table = find_table(database, "Made");
        std::vector<std::int32_t> ids;
        std::vector<std::int64_t> bigs;
        auto cursor = table.rows();
        while (const auto row = cursor.next()) {
            ids.push_back(std::get<std::int32_t>(row->at(0)));
            bigs.push_back(std::get<std::int64_t>(row->at(2)));
        }
        check(ids == std::vector<std::int32_t>({1, 2}), "ACE AutoNumber values were not generated");
        check(bigs == std::vector<std::int64_t>({42, -7}), "ACE LONG LONG values did not round-trip");
    }
}

void test_ace_ext_and_big_types(const std::filesystem::path& path) {
    std::filesystem::remove(path);
    {
        auto database = Database::create(
            path, DatabaseFormat::v2019,
            {TableBuilder("T")
                 .add_column(ColumnBuilder("Id", DataType::int32).with_auto_number())
                 .add_column(ColumnBuilder("When", DataType::extended_date_time))
                 .add_column(ColumnBuilder("Blob", DataType::big_binary))});
        check(database.tables().size() > 0, "the ACE type table was not created");
    }
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "T");
        std::vector<std::uint8_t> bytes(16);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            bytes[i] = static_cast<std::uint8_t>(i);
        }
        table.add_row({std::monostate{},
                       rea_jackcess::DateTimeValue{"2020-05-06T07:08:09.1234567"},
                       rea_jackcess::BlobValue{bytes}});
    }
    auto database = Database::open(path);
    auto table = find_table(database, "T");
    auto cursor = table.rows();
    const auto row = cursor.next();
    check(row.has_value(), "the ACE type row was not written");
    const auto& when = std::get<rea_jackcess::DateTimeValue>(row->at(1));
    check(when.iso8601.rfind("2020-05-06T07:08:09", 0) == 0, "EXT_DATE_TIME did not round-trip");
    const auto& blob = std::get<rea_jackcess::BlobValue>(row->at(2));
    check(blob.bytes.size() == 16 && blob.bytes[15] == 15, "BIG_BINARY did not round-trip");
}

void test_create_ace_empty(const std::filesystem::path& path, DatabaseFormat format, FileFormat expected) {
    std::filesystem::remove(path);
    {
        auto database = Database::create(path, format);
        check(database.file_format() == expected, "an empty ACE database has the wrong format");
    }
    auto reopened = Database::open(path);
    check(reopened.file_format() == expected, "the empty ACE database format changed on reopen");
}

}  // namespace

int main() {
    try {
        TemporaryDirectory directory;
        test_create_ace(directory.file("ace-create-v2007.accdb"), DatabaseFormat::v2007,
                        FileFormat::v2007);
        test_create_ace(directory.file("ace-create-v2010.accdb"), DatabaseFormat::v2010,
                        FileFormat::v2010);
        test_create_ace(directory.file("ace-create-v2016.accdb"), DatabaseFormat::v2016,
                        FileFormat::v2016);
        test_create_ace(directory.file("ace-create-v2019.accdb"), DatabaseFormat::v2019,
                        FileFormat::v2019);
        test_ace_ext_and_big_types(directory.file("ace-types.accdb"));
        test_create_ace_empty(directory.file("ace-empty-v2007.accdb"), DatabaseFormat::v2007,
                              FileFormat::v2007);
        test_create_ace_empty(directory.file("ace-empty-v2010.accdb"), DatabaseFormat::v2010,
                              FileFormat::v2010);
        test_create_ace_empty(directory.file("ace-empty-v2016.accdb"), DatabaseFormat::v2016,
                              FileFormat::v2016);
        test_create_ace_empty(directory.file("ace-empty-v2019.accdb"), DatabaseFormat::v2019,
                              FileFormat::v2019);
        std::cout << "ACE create tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ACE create tests failed: " << error.what() << '\n';
        return 1;
    }
}

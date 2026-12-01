// Inserts a plain row into the upstream extDateTestV2019 table whose table has a calculated column
// ([DateNormal]) plus a sparse variable-column layout, then checks the calculated result equals its
// source after reopen. The sample is local-only; the test skips (77) when it is absent.

#include "rea_jackcess/database.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <variant>

namespace {
using namespace rea_jackcess;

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
                ("rea-jackcess-calc-" + std::to_string(stamp));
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

std::string date_of(const Value& v) {
    if (const auto* d = std::get_if<DateTimeValue>(&v)) return d->iso8601;
    return {};
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: calculated_write_test <extDateTestV2019.accdb>\n";
        return 2;
    }
    if (!std::filesystem::exists(argv[1])) {
        std::cout << "calculated-column sample is missing: " << argv[1] << '\n';
        return 77;
    }
    try {
        TemporaryDirectory directory;
        const auto path = directory.file("calc.accdb");
        std::filesystem::copy_file(argv[1], path, std::filesystem::copy_options::overwrite_existing);
        {
            auto database = Database::open(path, DatabaseOpenMode::read_write);
            std::optional<Table> table;
            for (auto candidate : database.tables()) {
                if (candidate.name() == "Table1") {
                    table = candidate;
                }
            }
            check(table.has_value(), "the sample has no Table1");
            const auto before = table->row_count_header();
            table->add_row({std::monostate{}, std::string("claude"), std::monostate{},
                            DateTimeValue{"2020-05-06T07:08"}, std::monostate{}, std::monostate{}});
            check(table->row_count_header() == before + 1, "a row could not be inserted into the calculated-column table");
        }
        {
            auto database = Database::open(path);
            std::optional<Table> table;
            for (auto candidate : database.tables()) {
                if (candidate.name() == "Table1") {
                    table = candidate;
                }
            }
            bool found = false;
            auto cursor = table->rows();
            while (const auto row = cursor.next()) {
                if (std::get<std::string>(row->at(1)) == "claude") {
                    found = true;
                    const auto normal = date_of(row->at(3));
                    const auto calculated = date_of(row->at(5));
                    check(!normal.empty() && calculated == normal,
                          "the calculated column did not evaluate to its source column");
                }
            }
            check(found, "the inserted row did not survive reopen");
        }
        std::cout << "calculated write tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "calculated write tests failed: " << error.what() << '\n';
        return 1;
    }
}

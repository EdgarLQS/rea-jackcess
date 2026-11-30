#include "rea_jackcess/database.hpp"

#include "catalog/table_catalog.hpp"
#include "catalog/usage_map.hpp"
#include "page/data_page.hpp"
#include "page/page_file.hpp"
#include "page/page_types.hpp"
#include "util/little_endian.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>

namespace {

using rea_jackcess::Database;
using rea_jackcess::DatabaseFormat;
using rea_jackcess::DatabaseOpenMode;
using rea_jackcess::DataType;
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
                ("rea-jackcess-catalog-growth-" + std::to_string(stamp));
        std::filesystem::create_directories(path_);
    }

    ~TemporaryDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    std::filesystem::path file(const std::string& name) const { return path_ / name; }
    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

bool global_page_is_allocated(const std::filesystem::path& path, std::uint64_t page_number) {
    const auto file = rea_jackcess::detail::PageFile::open(path);
    const auto declaration_page = file.read_page(1);
    const auto declaration = rea_jackcess::detail::parse_data_page(file, 1, declaration_page);
    check(!declaration.rows.empty() && !declaration.rows.front().deleted &&
              !declaration.rows.front().overflow && declaration.rows.front().bytes.size() >= 5,
          "the database has an invalid global usage map");
    const auto& bytes = declaration.rows.front().bytes;
    check(bytes[0] == 0, "catalog growth fixture unexpectedly promoted the global usage map");
    const std::uint64_t first_page = rea_jackcess::detail::read_u32(bytes, 1);
    const std::uint64_t capacity = (bytes.size() - 5) * 8;
    check(page_number >= first_page && page_number - first_page < capacity,
          "the global inline usage map does not cover a catalog page");
    const auto bit = page_number - first_page;
    return (declaration_page.at(declaration.rows.front().start_offset + 5 + bit / 8) &
            (1u << (bit % 8))) == 0;
}

void test_catalog_page_growth(DatabaseFormat format, const std::filesystem::path& path) {
    constexpr int added_tables = 70;
    {
        auto database = Database::create(path, format, {});
        (void)database;
    }

    for (int index = 0; index < added_tables; ++index) {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        const auto name = "CatalogGrowth" + std::to_string(index);
        TableBuilder table(name);
        table.add_column("Id", DataType::int32);
        database.create_table(table);
    }

    auto reopened = Database::open(path);
    std::set<std::string> user_tables;
    for (const auto& table : reopened.tables()) {
        if (table.is_user_table()) {
            user_tables.insert(table.name());
        }
    }
    check(user_tables.size() == added_tables,
          "reopening did not find all user tables after MSysObjects page growth");
    for (int index = 0; index < added_tables; ++index) {
        check(user_tables.count("CatalogGrowth" + std::to_string(index)) != 0,
              "a created table is missing after MSysObjects page growth");
    }

    const auto file = rea_jackcess::detail::PageFile::open(path);
    const auto catalog = rea_jackcess::detail::read_table_schema_catalog(file);
    const auto system_table = std::find_if(catalog.tables.begin(), catalog.tables.end(), [](const auto& table) {
        return table.name == "MSysObjects";
    });
    check(system_table != catalog.tables.end(), "the system catalog has no MSysObjects definition");
    const auto owned_pages = rea_jackcess::detail::read_usage_map_pages(file,
                                                                        system_table->definition.owned_pages);
    check(owned_pages.size() >= 3,
          "creating 70 tables did not allocate multiple MSysObjects data pages");

    std::uint64_t live_catalog_rows = 0;
    for (const auto page_number : owned_pages) {
        const auto page = file.read_page(page_number);
        check(page[0] == static_cast<std::uint8_t>(rea_jackcess::detail::PageType::data) &&
                  rea_jackcess::detail::read_u32(page, 4) == system_table->definition_page_number,
              "MSysObjects owns a page with the wrong page type or table definition");
        const auto parsed = rea_jackcess::detail::parse_data_page(file, page_number, page);
        for (const auto& row : parsed.rows) {
            if (!row.deleted) {
                ++live_catalog_rows;
            }
        }
        check(global_page_is_allocated(path, page_number),
              "an MSysObjects data page is free in the global usage map");
    }
    check(live_catalog_rows == system_table->definition.row_count,
          "MSysObjects row count differs from its owned data pages");
}

DatabaseFormat parse_format(const std::string& text) {
    if (text == "v2000") {
        return DatabaseFormat::v2000;
    }
    if (text == "v2003") {
        return DatabaseFormat::v2003;
    }
    throw std::invalid_argument("format must be v2000 or v2003");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) {
        std::cerr << "usage: catalog_growth_test <v2000|v2003> [output-directory]\n";
        return 2;
    }
    try {
        std::unique_ptr<TemporaryDirectory> temporary;
        std::filesystem::path directory;
        if (argc == 3) {
            directory = argv[2];
            std::filesystem::create_directories(directory);
        } else {
            temporary = std::make_unique<TemporaryDirectory>();
            directory = temporary->path();
        }
        test_catalog_page_growth(parse_format(argv[1]), directory / "catalog-growth.mdb");
        std::cout << "MSysObjects catalog page growth tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "catalog growth tests failed: " << error.what() << '\n';
        return 1;
    }
}

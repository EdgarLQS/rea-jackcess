#include "rea_jackcess/database.hpp"

#include "catalog/table_catalog.hpp"
#include "catalog/usage_map.hpp"
#include "page/data_page.hpp"
#include "page/page_file.hpp"
#include "util/little_endian.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t index_level_offset = 26;

using rea_jackcess::Database;
using rea_jackcess::DatabaseFormat;
using rea_jackcess::DatabaseOpenMode;
using rea_jackcess::DataType;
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
                ("rea-jackcess-merge-" + std::to_string(stamp));
        std::filesystem::create_directories(path_);
    }

    ~TemporaryDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

Table find_table(const Database& database, const std::string& name) {
    for (const auto& candidate : database.tables()) {
        if (candidate.is_user_table() && candidate.name() == name) {
            return candidate;
        }
    }
    throw std::runtime_error("missing table " + name);
}

// Returns the pages the index's own usage map still claims, including its root, leaves, and nodes.
std::set<std::uint64_t> index_page_numbers(const std::filesystem::path& path,
                                          const std::string& table_name) {
    auto file = rea_jackcess::detail::PageFile::open(path);
    const auto catalog = rea_jackcess::detail::read_table_schema_catalog(file);
    for (const auto& table : catalog.tables) {
        if (table.name != table_name) {
            continue;
        }
        const auto& index = table.definition.physical_indexes.at(0);
        const auto pages = rea_jackcess::detail::read_usage_map_pages(file, index.owned_pages);
        return {pages.begin(), pages.end()};
    }
    throw std::runtime_error(table_name + " table is missing from the catalog");
}

std::size_t index_page_count(const std::filesystem::path& path, const std::string& table_name) {
    return index_page_numbers(path, table_name).size();
}

std::uint64_t index_root_page(const std::filesystem::path& path, const std::string& table_name) {
    auto file = rea_jackcess::detail::PageFile::open(path);
    const auto catalog = rea_jackcess::detail::read_table_schema_catalog(file);
    for (const auto& table : catalog.tables) {
        if (table.name == table_name) {
            return table.definition.physical_indexes.at(0).root_page_number;
        }
    }
    throw std::runtime_error(table_name + " table is missing from the catalog");
}

std::uint8_t index_root_level(const std::filesystem::path& path, const std::string& table_name) {
    auto file = rea_jackcess::detail::PageFile::open(path);
    const auto catalog = rea_jackcess::detail::read_table_schema_catalog(file);
    for (const auto& table : catalog.tables) {
        if (table.name != table_name) {
            continue;
        }
        const auto root = table.definition.physical_indexes.at(0).root_page_number;
        return file.read_page(root).at(index_level_offset);
    }
    throw std::runtime_error(table_name + " table is missing from the catalog");
}

bool global_page_is_free(const std::filesystem::path& path, std::uint64_t page_number) {
    const auto file = rea_jackcess::detail::PageFile::open(path);
    const auto declaration_page = file.read_page(1);
    const auto declaration = rea_jackcess::detail::parse_data_page(file, 1, declaration_page);
    check(!declaration.rows.empty() && !declaration.rows.front().deleted &&
              !declaration.rows.front().overflow && declaration.rows.front().bytes.size() >= 5,
          "fixture has an invalid global usage map");
    const auto& bytes = declaration.rows.front().bytes;
    std::vector<std::uint8_t> bitmap;
    std::uint64_t bit = 0;
    std::uint64_t bit_offset = 0;
    if (bytes[0] == 0) {
        const auto first_page = rea_jackcess::detail::read_u32(bytes, 1);
        const auto capacity = static_cast<std::uint64_t>(bytes.size() - 5) * 8;
        if (page_number < first_page || page_number - first_page >= capacity) {
            return false;
        }
        bitmap = declaration_page;
        bit = page_number - first_page;
        bit_offset = declaration.rows.front().start_offset + 5;
    } else if (bytes[0] == 1) {
        constexpr std::uint64_t bitmap_offset = 4;
        const auto pages_per_bitmap = (file.format().page_size - bitmap_offset) * 8;
        const auto slot = page_number / pages_per_bitmap;
        if (slot >= (bytes.size() - 1) / 4) {
            return false;
        }
        const auto bitmap_page = rea_jackcess::detail::read_u32(bytes, 1 + slot * 4);
        if (bitmap_page == 0 || bitmap_page >= file.page_count()) {
            return false;
        }
        bitmap = file.read_page(bitmap_page);
        bit = page_number % pages_per_bitmap;
        bit_offset = bitmap_offset;
    } else {
        throw std::runtime_error("fixture has an unsupported global usage map");
    }
    return (bitmap.at(bit_offset + bit / 8) & (1u << (bit % 8))) != 0;
}

std::vector<std::int32_t> index_order(const Database& database) {
    auto table = find_table(database, "Merged");
    std::vector<std::int32_t> keys;
    for (auto cursor = table.rows_by_index("ByKey"); auto row = cursor.next();) {
        keys.push_back(std::get<std::int32_t>(row->at(0)));
    }
    return keys;
}

void test_merge(DatabaseFormat format, const std::filesystem::path& path) {
    constexpr int total_rows = 1200;
    Database::create(path, format,
                     {TableBuilder("Merged")
                          .add_column("Key", DataType::int32)
                          .add_column("Label", DataType::text)
                          .add_index(rea_jackcess::IndexBuilder("ByKey", "Key"))});

    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Merged");
        std::vector<std::vector<Value>> rows;
        rows.reserve(total_rows);
        for (int key = 1; key <= total_rows; ++key) {
            rows.push_back({std::int32_t{key}, std::string("row")});
        }
        table.add_rows(rows);
        check(table.row_count_header() == total_rows, "the merge fixture did not insert every row");
        check(index_order(database).size() == total_rows, "the index scan lost rows after the inserts");
    }

    const auto pages_after_insert = index_page_count(path, "Merged");
    check(pages_after_insert >= 4,
          "the fixture needs several index pages to exercise merging, got " +
              std::to_string(pages_after_insert));

    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Merged");
        // Keep every fortieth row so the deletions are spread across every leaf. The row ids are
        // collected first: an open index cursor must not outlive a rewrite of the pages it reads.
        std::vector<std::int32_t> keep;
        std::vector<rea_jackcess::RowId> doomed;
        for (auto cursor = table.rows_by_index("ByKey"); auto row = cursor.next();) {
            const auto key = std::get<std::int32_t>(row->at(0));
            if (key % 40 == 0) {
                keep.push_back(key);
                continue;
            }
            doomed.push_back(row->id());
        }
        check(doomed.size() == total_rows - 30,
              "unexpected number of selected rows: " + std::to_string(doomed.size()));
        for (const auto& row_id : doomed) {
            table.delete_row(row_id);
        }
        check(table.row_count_header() == 30, "the table row count is wrong after the deletes");

        // The survivors must stay reachable through the index and in ascending order.
        const auto ordered = index_order(database);
        check(ordered.size() == keep.size(), "the index scan does not return every survivor");
        check(ordered == keep, "the index scan order changed after the deletes");
        for (const auto key : keep) {
            const auto found = table.find_row_by_index("ByKey", std::vector<Value>{std::int32_t{key}});
            check(found.has_value(), "a surviving key is missing from the index: " +
                                         std::to_string(key));
        }
        check(!table.find_row_by_index("ByKey", std::vector<Value>{std::int32_t{41}}).has_value(),
              "a deleted key is still present in the index");
    }

    const auto pages_after_delete = index_page_count(path, "Merged");
    check(pages_after_delete < pages_after_insert,
          "deleting most rows did not release index pages: " + std::to_string(pages_after_insert) +
              " -> " + std::to_string(pages_after_delete));
    check(pages_after_delete <= 2,
          "the merged index should fit in a root leaf page, still uses " +
              std::to_string(pages_after_delete));

    {
        // A fresh handle proves the merged pages serialize and reparse consistently.
        auto reopened = Database::open(path);
        auto table = find_table(reopened, "Merged");
        check(table.row_count_header() == 30, "the reopened table lost rows");
        const auto ordered = index_order(reopened);
        check(ordered.size() == 30, "the reopened index scan lost rows");
        for (std::size_t index = 0; index < ordered.size(); ++index) {
            check(ordered[index] == static_cast<std::int32_t>((index + 1) * 40),
                  "the reopened index order is wrong at position " + std::to_string(index));
        }
    }
}

std::string long_index_key(int id) {
    std::string key = std::to_string(id);
    key.insert(0, 6 - key.size(), '0');
    std::uint32_t state = static_cast<std::uint32_t>(id) * 0x9e3779b9u;
    constexpr char alphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    while (key.size() < 240) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        key.push_back(alphabet[state % (sizeof(alphabet) - 1)]);
    }
    return key;
}

std::vector<std::string> long_index_order(const Database& database) {
    auto table = find_table(database, "NodeMerge");
    std::vector<std::string> keys;
    for (auto cursor = table.rows_by_index("ByLongKey"); auto row = cursor.next();) {
        keys.push_back(std::get<std::string>(row->at(1)));
    }
    return keys;
}

void test_node_merge(DatabaseFormat format, const std::filesystem::path& path) {
    constexpr int total_rows = 2400;
    constexpr int keep_every = 400;
    constexpr int kept_rows = total_rows / keep_every;
    Database::create(path, format,
                     {TableBuilder("NodeMerge")
                          .add_column("Id", DataType::int32)
                          .add_column("Key", DataType::text)
                          .add_index(rea_jackcess::IndexBuilder("ByLongKey", "Key"))});

    std::vector<std::string> keep_keys;
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "NodeMerge");
        std::vector<std::vector<Value>> rows;
        rows.reserve(total_rows);
        for (int id = 1; id <= total_rows; ++id) {
            auto key = long_index_key(id);
            if (id % keep_every == 0) {
                keep_keys.push_back(key);
            }
            rows.push_back({std::int32_t{id}, std::move(key)});
        }
        table.add_rows(rows);
        check(table.row_count_header() == total_rows,
              "the node-merge fixture did not insert every row");
        check(long_index_order(database).size() == total_rows,
              "the long-key index scan lost rows after the inserts");
    }

    const auto level_after_insert = index_root_level(path, "NodeMerge");
    check(level_after_insert >= 2,
          "the fixture needs a multi-level index root, got level " +
              std::to_string(level_after_insert));
    const auto original_pages = index_page_numbers(path, "NodeMerge");
    const auto root_page = index_root_page(path, "NodeMerge");
    check(original_pages.count(root_page) != 0,
          "the initial index usage map does not include its root page");
    const auto pages_after_insert = original_pages.size();
    check(pages_after_insert >= 16,
          "the fixture needs many leaf and node pages, got " +
              std::to_string(pages_after_insert));

    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "NodeMerge");
        std::vector<rea_jackcess::RowId> doomed;
        for (auto cursor = table.rows_by_index("ByLongKey"); auto row = cursor.next();) {
            const auto id = std::get<std::int32_t>(row->at(0));
            if (id % keep_every != 0) {
                doomed.push_back(row->id());
            }
        }
        check(doomed.size() == total_rows - kept_rows,
              "unexpected number of selected long-key rows: " +
                  std::to_string(doomed.size()));
        for (const auto& row_id : doomed) {
            table.delete_row(row_id);
        }
        check(table.row_count_header() == kept_rows,
              "the node-merge table row count is wrong after deletes");
        check(long_index_order(database) == keep_keys,
              "the long-key index scan lost or reordered surviving rows");
        for (const auto& key : keep_keys) {
            check(table.find_row_by_index("ByLongKey", std::vector<Value>{key}).has_value(),
                  "a surviving long key is missing from the index");
        }
        check(!table.find_row_by_index("ByLongKey", std::vector<Value>{long_index_key(1)}).has_value(),
              "a deleted long key is still present in the index");
    }

    check(index_root_level(path, "NodeMerge") == 0,
          "the index root did not collapse back to a leaf");
    const auto pages_after_delete = index_page_numbers(path, "NodeMerge");
    check(pages_after_delete == std::set<std::uint64_t>{root_page},
          "the collapsed index should retain only its root page");
    check(!global_page_is_free(path, root_page),
          "the retained index root was marked free in the global usage map");
    for (const auto page : original_pages) {
        if (page != root_page) {
            check(global_page_is_free(path, page),
                  "a merged-away index page was not returned to the global usage map");
        }
    }

    auto reopened = Database::open(path);
    auto table = find_table(reopened, "NodeMerge");
    check(table.row_count_header() == kept_rows,
          "the reopened node-merge table lost rows");
    check(long_index_order(reopened) == keep_keys,
          "the reopened node-merge index scan changed surviving keys");
}

int parse_format(const std::string& text) { return text == "v2003" ? 1 : 0; }

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) {
        std::cerr << "usage: index_merge_test <v2000|v2003> [output-directory]\n";
        return 2;
    }
    const auto format = parse_format(argv[1]) == 1 ? DatabaseFormat::v2003 : DatabaseFormat::v2000;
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
        test_merge(format, directory / "merge.mdb");
        test_node_merge(format, directory / "nodes.mdb");
        std::cout << "index merge tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "index merge tests failed: " << error.what() << '\n';
        return 1;
    }
}

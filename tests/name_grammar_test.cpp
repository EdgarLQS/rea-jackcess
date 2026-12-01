// Object-name grammar: which catalog rows become tables, and what each table contains.
//
// The committed fixtures are written by the fixed Jackcess 5.2.0 JAR (see
// tools/validation/JackcessNameGrammarFixture.java and tests/fixtures/orphan-tables/README.md).
// The fixed JAR keeps an in-memory name map and table cache; this test pins the catalog-driven
// behaviour of this library and the divergences from the JAR observed on these fixtures.

#include "catalog/table_catalog.hpp"
#include "page/page_file.hpp"
#include "rea_jackcess/database.hpp"
#include "rea_jackcess/table.hpp"

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using rea_jackcess::Database;
using rea_jackcess::Table;

void check(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

// Renders a UTF-8 name as its UTF-16 code units, so look-alikes stay distinguishable in failures.
std::string describe(const std::string& name) {
    std::string result = "[";
    for (std::size_t index = 0; index < name.size();) {
        const auto lead = static_cast<unsigned char>(name[index]);
        std::uint32_t unit = lead;
        std::size_t width = 1;
        if ((lead & 0xe0) == 0xc0) {
            unit = ((lead & 0x1fu) << 6) | (static_cast<unsigned char>(name[index + 1]) & 0x3fu);
            width = 2;
        } else if ((lead & 0xf0) == 0xe0) {
            unit = ((lead & 0x0fu) << 12) |
                   ((static_cast<unsigned char>(name[index + 1]) & 0x3fu) << 6) |
                   (static_cast<unsigned char>(name[index + 2]) & 0x3fu);
            width = 3;
        }
        result += std::to_string(unit) + " ";
        index += width;
    }
    return result + "]";
}

Table* find(std::vector<Table>& tables, const std::string& name) {
    for (auto& table : tables) {
        if (table.name() == name) {
            return &table;
        }
    }
    return nullptr;
}

std::vector<std::int32_t> first_column(Table& table) {
    std::vector<std::int32_t> values;
    auto rows = table.rows();
    while (auto row = rows.next()) {
        values.push_back(std::get<std::int32_t>(row->values().front()));
    }
    return values;
}

void expect_user_tables(const std::filesystem::path& path,
                        const std::vector<std::string>& expected) {
    auto database = Database::open(path);
    auto tables = database.tables();
    std::vector<std::string> users;
    for (const auto& table : tables) {
        if (table.is_user_table() && table.is_listed()) {
            users.push_back(table.name());
        }
    }
    bool same = users.size() == expected.size();
    for (std::size_t index = 0; same && index < users.size(); ++index) {
        same = users[index] == expected[index];
    }
    if (!same) {
        std::string message = path.filename().string() + ": user tables";
        for (const auto& name : users) {
            message += " " + describe(name);
        }
        message += "; expected";
        for (const auto& name : expected) {
            message += " " + describe(name);
        }
        check(false, message);
    }
}

void expect_catalog_tables(const std::filesystem::path& path,
                           const std::vector<std::string>& expected) {
    const auto file = rea_jackcess::detail::PageFile::open(path);
    const auto catalog = rea_jackcess::detail::read_table_schema_catalog(file);
    std::vector<std::string> users;
    for (const auto& table : catalog.tables) {
        if (table.is_user_table && table.is_listed) {
            users.push_back(table.name);
        }
    }
    bool same = users.size() == expected.size();
    for (std::size_t index = 0; same && index < users.size(); ++index) {
        same = users[index] == expected[index];
    }
    if (!same) {
        std::string message = path.filename().string() + ": catalog user tables";
        for (const auto& table : catalog.tables) {
            if (table.is_user_table) {
                message += " " + describe(table.name) + "(listed=" +
                           (table.is_listed ? "true" : "false") + ")";
            }
        }
        message += "; expected";
        for (const auto& name : expected) {
            message += " " + describe(name);
        }
        check(false, message);
    }
}

// Every Type=1 row under the Tables container remains readable. The catalog index supplies the
// enumeration order, then Jackcess keeps only the first case-insensitive name in its table set.
void run_jet4_fixture(const std::filesystem::path& path) {
    const std::vector<std::string> expected{"Plain", "xµ", "Drop", "Hidden"};
    expect_user_tables(path, expected);
    expect_catalog_tables(path, expected);

    auto database = Database::open(path);
    auto tables = database.tables();

    auto* plain = find(tables, "Plain");
    check(plain != nullptr, "Plain is missing");
    check(plain->indexes().size() == 1 && (plain->indexes().front().flags & 0x01) != 0,
          "Plain lost its primary key");
    check(first_column(*plain) == std::vector<std::int32_t>{1}, "Plain rows differ");

    // xµ and xμ fold to the same catalog name. Both rows remain readable, while only the first
    // name in catalog-index order is listed.
    for (const auto* name : {"xµ", "xμ"}) {
        auto* table = find(tables, name);
        check(table != nullptr, std::string(name) + " is missing");
        check(first_column(*table) == std::vector<std::int32_t>({3, 4}),
              std::string(name) + ": rows differ");
    }
    check(find(tables, "xµ")->is_listed(), "xµ should be listed by the catalog index");
    check(!find(tables, "xμ")->is_listed(), "xμ should be readable but absent from the catalog index");
    // Both definitions retain their own primary-key index.
    check(find(tables, "xµ")->columns().size() == 1 &&
              find(tables, "xµ")->indexes().size() == 1 &&
              find(tables, "xμ")->columns().size() == 1 &&
              find(tables, "xμ")->indexes().size() == 1,
          "the case-folded catalog entries lost their definitions");

    // Drop has no table index; Hidden is a renamed F_FFFE entry with the hidden flag.
    for (const auto* name : {"Drop", "Hidden"}) {
        auto* table = find(tables, name);
        check(table != nullptr, std::string(name) + " is missing");
        check(table->is_hidden() == (std::string(name) == "Hidden"), "is_hidden differs for " + std::string(name));
        check(table->indexes().empty(), std::string(name) + ": expected no index");
        check(first_column(*table).size() == 1, std::string(name) + ": expected one row");
    }
    check(first_column(*find(tables, "Hidden")) == std::vector<std::int32_t>{2}, "Hidden row differs");

    // The F_ name is not listed because its Type=1 entry was renamed to xμ or Hidden.
    check(find(tables, "F_FDD0") == nullptr, "the demoted F_FDD0 entry is still listed");
    check(find(tables, "F_FFFE") == nullptr, "the demoted F_FFFE entry is still listed");
}

void run_ace_fixture(const std::filesystem::path& path) {
    expect_user_tables(path, {"xµ", "x豈", "x豉", "xµa"});
    auto database = Database::open(path);
    auto tables = database.tables();
    std::vector<std::int32_t> ids;
    for (const auto* name : {"xµ", "x豈", "x豉", "xµa"}) {
        auto* table = find(tables, name);
        check(table != nullptr, std::string(name) + " is missing");
        auto rows = first_column(*table);
        check(rows.size() == 1, std::string(name) + ": expected one row");
        ids.push_back(rows.front());
    }
    check(ids == std::vector<std::int32_t>({2, 3, 4, 5}), "ACE rows differ");
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc != 4) {
        std::cerr << "usage: name_grammar_test <v2000.mdb> <v2003.mdb> <v2016.accdb>\n";
        return 2;
    }
    std::vector<std::filesystem::path> fixtures{argv[1], argv[2], argv[3]};
    for (const auto& path : fixtures) {
        if (!std::filesystem::exists(path)) {
            std::cout << "name grammar fixture is missing: " << path << '\n';
            return 77;
        }
    }
    try {
        run_jet4_fixture(fixtures[0]);
        run_jet4_fixture(fixtures[1]);
        run_ace_fixture(fixtures[2]);
        std::cout << "name grammar tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "name grammar tests failed: " << error.what() << '\n';
        return 1;
    }
}

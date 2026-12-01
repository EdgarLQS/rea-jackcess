// Exercises ACE ordinary-table row editing against samples written by the fixed Jackcess 5.2.0
// JAR (or existing upstream ACE samples). Every file is copied first; the source is never touched.

#include "rea_jackcess/database.hpp"

#include "catalog/table_catalog.hpp"
#include "catalog/usage_map.hpp"
#include "page/data_page.hpp"
#include "page/page_file.hpp"
#include "page/page_types.hpp"
#include "util/little_endian.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using rea_jackcess::BlobValue;
using rea_jackcess::Database;
using rea_jackcess::DatabaseError;
using rea_jackcess::DatabaseOpenMode;
using rea_jackcess::DateTimeValue;
using rea_jackcess::DecimalValue;
using rea_jackcess::GuidValue;
using rea_jackcess::MemoValue;
using rea_jackcess::Row;
using rea_jackcess::Table;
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
                ("rea-jackcess-ace-write-" + std::to_string(stamp));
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
    const auto found = std::find_if(tables.begin(), tables.end(), [&](const Table& table) {
        return table.name() == name;
    });
    check(found != tables.end(), "table " + name + " is missing from the catalog");
    return *found;
}

bool same_value(const Value& left, const Value& right) {
    if (left.index() != right.index()) {
        return false;
    }
    if (std::holds_alternative<std::monostate>(left)) {
        return true;
    }
    if (const auto* value = std::get_if<bool>(&left)) {
        return *value == std::get<bool>(right);
    }
    if (const auto* value = std::get_if<std::int8_t>(&left)) {
        return *value == std::get<std::int8_t>(right);
    }
    if (const auto* value = std::get_if<std::int16_t>(&left)) {
        return *value == std::get<std::int16_t>(right);
    }
    if (const auto* value = std::get_if<std::int32_t>(&left)) {
        return *value == std::get<std::int32_t>(right);
    }
    if (const auto* value = std::get_if<std::int64_t>(&left)) {
        return *value == std::get<std::int64_t>(right);
    }
    if (const auto* value = std::get_if<float>(&left)) {
        return *value == std::get<float>(right);
    }
    if (const auto* value = std::get_if<double>(&left)) {
        return *value == std::get<double>(right);
    }
    if (const auto* value = std::get_if<std::string>(&left)) {
        return *value == std::get<std::string>(right);
    }
    if (const auto* value = std::get_if<DecimalValue>(&left)) {
        return value->text == std::get<DecimalValue>(right).text;
    }
    if (const auto* value = std::get_if<DateTimeValue>(&left)) {
        return value->iso8601 == std::get<DateTimeValue>(right).iso8601;
    }
    if (const auto* value = std::get_if<GuidValue>(&left)) {
        return value->text == std::get<GuidValue>(right).text;
    }
    if (const auto* value = std::get_if<MemoValue>(&left)) {
        // The reader also returns the stored raw payload; only the decoded text is comparable
        // with a caller-supplied value (which carries no raw bytes).
        return value->text == std::get<MemoValue>(right).text;
    }
    if (const auto* value = std::get_if<BlobValue>(&left)) {
        return value->bytes == std::get<BlobValue>(right).bytes;
    }
    return false;
}

std::optional<Row> find_id(Table& table, std::int32_t id) {
    auto cursor = table.rows();
    while (const auto row = cursor.next()) {
        if (std::get<std::int32_t>(row->at(0)) == id) {
            return row;
        }
    }
    return std::nullopt;
}

struct Case {
    std::string table;        // Table to edit.
    std::int32_t id;          // Value of the leading LONG column.
    std::size_t initial_rows; // Expected row count before editing.
    std::vector<Value> row;   // Full row to insert, including the leading id.
    std::size_t update_index; // Column changed by the update step.
    Value update_value;       // New value for that column.
    bool check_index = false; // Whether the leading column has a usable primary-key index.
};

Case make_case(const std::string& profile) {
    if (profile == "v2016") {
        return {"V2016Data", 10, 3,
                {std::int32_t{10},
                 true,
                 std::string("added"),
                 DecimalValue{"7.1250"},
                 DateTimeValue{"2024-05-06T07:08:09"},
                 GuidValue{"{00112233-4455-6677-8899-aabbccddeeff}"},
                 MemoValue{"ace memo", {}},
                 BlobValue{{9, 8, 7}}},
                2, std::string("updated"), true};
    }
    if (profile == "v2010") {
        return {"Table1", 900, 2,
                {std::int32_t{900}, std::string("Widget"), DecimalValue{"12.3400"},
                 std::int32_t{5}},
                1, std::string("updated")};
    }
    if (profile == "v2007") {
        return {"F_FDD0", 900, 0, {std::int32_t{900}, std::string("odd name")},
                1, std::string("updated")};
    }
    if (profile == "int64") {
        return {"BigIntTable", 900, 4,
                {std::int32_t{900}, std::int64_t{9223372036854775807LL}},
                1, std::int64_t{-99}};
    }
    if (profile == "v2019") {
        return {"Plain", 900, 2,
                {std::int32_t{900}, std::string("v2019"), DecimalValue{"3.1400"},
                 std::int64_t{-42}},
                1, std::string("updated")};
    }
    throw std::runtime_error("unknown ACE write profile: " + profile);
}

void run(const std::filesystem::path& source, const std::string& profile) {
    const Case test_case = make_case(profile);
    TemporaryDirectory directory;
    const auto path = directory.file("ace-write.accdb");
    std::filesystem::copy_file(source, path);

    rea_jackcess::RowId row_id;
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, test_case.table);
        check(table.row_count_header() == test_case.initial_rows,
              "unexpected initial ACE row count");

        // Some upstream samples mark the leading column AutoNumber; honor the explicit id.
        table.allow_auto_number_insert(true);
        row_id = table.add_row(test_case.row);
        check(table.row_count_header() == test_case.initial_rows + 1,
              "adding an ACE row did not raise the row count");

        const auto added = find_id(table, test_case.id);
        check(added.has_value(), "the added ACE row was not readable");
        check(added->size() == test_case.row.size(), "the added ACE row has the wrong width");
        for (std::size_t index = 0; index < test_case.row.size(); ++index) {
            check(same_value(added->at(index), test_case.row[index]),
                  "an added ACE row did not round-trip its values at column " +
                      std::to_string(index));
        }

        if (test_case.check_index) {
            check(!table.indexes().empty(), "the ACE sample should expose its primary-key index");
            const std::string primary_index = table.indexes().front().name;
            check(table.find_row_by_index(primary_index, test_case.id).has_value(),
                  "the ACE primary-key index does not contain the added row");
        }

        std::vector<Value> changed = test_case.row;
        changed[test_case.update_index] = test_case.update_value;
        table.update_row(row_id, changed);
        const auto updated = find_id(table, test_case.id);
        check(updated && same_value(updated->at(test_case.update_index), test_case.update_value),
              "updating an ACE row did not change its value");

        table.delete_row(row_id);
        check(table.row_count_header() == test_case.initial_rows,
              "deleting an ACE row did not lower the row count");
        if (test_case.check_index) {
            const std::string primary_index = table.indexes().front().name;
            check(!table.find_row_by_index(primary_index, test_case.id),
                  "the ACE primary-key index still contains the deleted row");
        }
    }
    {
        auto database = Database::open(path);
        auto table = find_table(database, test_case.table);
        check(table.row_count_header() == test_case.initial_rows,
              "the ACE row delete did not persist");
        check(!find_id(table, test_case.id), "the deleted ACE row is still present after reopen");
    }
}

void run_extras(const std::filesystem::path& source) {
    TemporaryDirectory directory;
    const auto path = directory.file("ace-extras.accdb");
    std::filesystem::copy_file(source, path);
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto parent = database.create_table(
            rea_jackcess::TableBuilder("CppParent")
                .add_column("Id", rea_jackcess::DataType::int32)
                .add_column("Name", rea_jackcess::DataType::text)
                .add_index(rea_jackcess::IndexBuilder("PrimaryKey", "Id", true)
                               .with_primary_key()));
        auto child = database.create_table(
            rea_jackcess::TableBuilder("CppChild")
                .add_column("Id", rea_jackcess::DataType::int32)
                .add_column("ParentId", rea_jackcess::DataType::int32));
        parent.add_row({std::int32_t{1}, std::string("p1")});

        // Saving properties right after create_table proves the cached system-catalog definition
        // was refreshed after the catalog rows were appended.
        rea_jackcess::PropertyMapInfo early{"", 0, {}};
        early.put("Note", std::string("created"));
        child.save_property_maps({early});
        check(child.property_maps().size() == 1,
              "ACE properties saved on a newly created table are unreadable");

        database.create_relationship(
            rea_jackcess::RelationshipBuilder("CppRel", "CppParent", "CppChild")
                .add_columns("Id", "ParentId")
                .with_referential_integrity()
                .with_cascade_deletes());
        child.add_row({std::int32_t{10}, std::int32_t{1}});

        bool rejected = false;
        try {
            child.add_row({std::int32_t{11}, std::int32_t{99}});
        } catch (const DatabaseError&) {
            rejected = true;
        }
        check(rejected, "an ACE row violating the new foreign key was accepted");

        child.add_index(rea_jackcess::IndexBuilder("IxParent", "ParentId"));
        check(child.indexes().size() == 2, "adding an ACE index did not update the table");
        check(database.relationships().size() == 1, "the ACE relationship was not catalogued");
    }
    {
        auto database = Database::open(path);
        const auto relationships = database.relationships();
        check(relationships.size() == 1 && relationships.front().name == "CppRel",
              "the ACE relationship did not survive a reopen");
        auto child = find_table(database, "CppChild");
        check(child.indexes().size() == 2, "the ACE index did not survive a reopen");
        const auto maps = child.property_maps();
        check(maps.size() == 1 &&
                  same_value(maps.front().get_value("Note"), Value{std::string("created")}),
              "the ACE property did not survive a reopen");
        check(child.row_count_header() == 1, "the rejected ACE row changed the row count");
    }
}

void run_properties(const std::filesystem::path& source) {
    TemporaryDirectory directory;
    const auto path = directory.file("ace-props.accdb");
    std::filesystem::copy_file(source, path);
    std::size_t name_map_bytes = 0;
    std::size_t property_count = 0;
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Table1");
        auto maps = table.property_maps();
        check(!maps.empty(), "the ACE sample should expose a table property block");
        auto& map = maps.front();
        property_count = map.properties.size();
        const auto* name_map = map.find("NameMap");
        check(name_map != nullptr && !name_map->raw_value.empty(),
              "the ACE sample should retain its unknown NameMap property");
        name_map_bytes = name_map->raw_value.size();
        map.put("CppNote", std::string("ace property"));
        table.save_property_maps(maps);
    }
    {
        auto database = Database::open(path);
        auto table = find_table(database, "Table1");
        const auto maps = table.property_maps();
        check(!maps.empty(), "the ACE property block disappeared after saving");
        const auto& map = maps.front();
        check(map.properties.size() == property_count + 1,
              "saving ACE properties did not add exactly one property");
        check(same_value(map.get_value("CppNote"), Value{std::string("ace property")}),
              "the saved ACE property was not read back");
        const auto* name_map = map.find("NameMap");
        check(name_map != nullptr && name_map->raw_value.size() == name_map_bytes,
              "the unknown ACE property was not preserved byte for byte");
    }
}

std::vector<std::uint8_t> read_file(const std::filesystem::path& path);

void run_properties_reject(const std::filesystem::path& source) {
    TemporaryDirectory directory;
    const auto path = directory.file("ace-props-reject.accdb");
    std::filesystem::copy_file(source, path);
    const auto before = read_file(path);
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Table1");
        auto maps = table.property_maps();
        check(!maps.empty(), "the ACE sample should expose a table property block");
        maps.front().put("CppNote", std::string("unsupported"));
        bool rejected = false;
        try {
            table.save_property_maps(maps);
        } catch (const DatabaseError& error) {
            rejected = error.code() == rea_jackcess::DatabaseErrorCode::unsupported_operation;
        }
        check(rejected, "saving properties with an unencodable system collation was not rejected");
    }
    check(read_file(path) == before,
          "a rejected ACE property save modified the database file");
}

std::vector<std::uint8_t> read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    check(input.good(), "could not read the database file");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void run_reject(const std::filesystem::path& source) {
    TemporaryDirectory directory;
    const auto path = directory.file("ace-reject.accdb");
    std::filesystem::copy_file(source, path);
    const auto before = read_file(path);
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = find_table(database, "Table1");
        bool rejected = false;
        try {
            table.add_row(std::vector<Value>(table.columns().size(), std::monostate{}));
        } catch (const DatabaseError& error) {
            rejected = error.code() == rea_jackcess::DatabaseErrorCode::unsupported_operation;
        }
        check(rejected, "writing to an ACE table with complex columns was not rejected");
    }
    check(read_file(path) == before,
          "a rejected ACE write modified the database file");
}

void run_create(const std::filesystem::path& source) {
    TemporaryDirectory directory;
    const auto path = directory.file("ace-create.accdb");
    std::filesystem::copy_file(source, path);
    {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        auto table = database.create_table(
            rea_jackcess::TableBuilder("CppCreated")
                .add_column(rea_jackcess::ColumnBuilder("Id", rea_jackcess::DataType::int32)
                                .with_auto_number())
                .add_column("Name", rea_jackcess::DataType::text)
                .add_column(rea_jackcess::ColumnBuilder("Amount", rea_jackcess::DataType::money))
                .add_column(rea_jackcess::ColumnBuilder("Big", rea_jackcess::DataType::int64))
                .add_index(rea_jackcess::IndexBuilder("PrimaryKey", "Id", true)
                               .with_primary_key()));
        check(table.name() == "CppCreated" && table.columns().size() == 4,
              "the ACE create_table result has the wrong shape");
        check(table.columns()[3].type == rea_jackcess::DataType::int64,
              "the ACE create_table result lost the LONG LONG column");
        table.add_rows({{std::monostate{}, std::string("a"), DecimalValue{"1.0000"},
                         std::int64_t{5}},
                        {std::monostate{}, std::string("b"), DecimalValue{"2.5000"},
                         std::int64_t{-6}}});
        check(table.row_count_header() == 2, "inserting into a new ACE table failed");
        auto cursor = table.rows();
        std::vector<std::int32_t> ids;
        while (const auto row = cursor.next()) {
            ids.push_back(std::get<std::int32_t>(row->at(0)));
        }
        check(ids == std::vector<std::int32_t>({1, 2}),
              "AutoNumber values were not generated in the new ACE table");

        auto second = database.create_table(
            rea_jackcess::TableBuilder("CppSecond").add_column("Id", rea_jackcess::DataType::int32));
        check(second.name() == "CppSecond", "creating a second ACE table failed");
    }
    {
        auto database = Database::open(path);
        auto table = find_table(database, "CppCreated");
        check(table.row_count_header() == 2, "the new ACE table did not survive a reopen");
        check(find_table(database, "CppSecond").columns().size() == 1,
              "the second ACE table did not survive a reopen");
    }
}

// Creating many tables in an ACE database exhausts the first MSysObjects data page, splits the
// system indexes and eventually promotes their owned-page maps to reference bitmaps. Each table is
// created through its own read-write handle, so every step reopens and re-parses the grown catalog.
void run_create_growth(const std::filesystem::path& source, int table_count) {
    TemporaryDirectory directory;
    const auto path = directory.file("ace-create-growth.accdb");
    std::filesystem::copy_file(source, path);
    // The source sample may already carry user tables, so the baseline counts only its own there.
    const auto growth_table_count = [&] {
        auto database = Database::open(path);
        std::size_t count = 0;
        for (const auto& table : database.tables()) {
            if (table.is_user_table() && table.name().rfind("AceGrowth", 0) == 0) {
                ++count;
            }
        }
        return count;
    };
    const std::size_t baseline = growth_table_count();
    std::vector<std::string> table_names;
    for (int index = 0; index < table_count; ++index) {
        auto database = Database::open(path, DatabaseOpenMode::read_write);
        database.create_table(
            rea_jackcess::TableBuilder("AceGrowth" + std::to_string(baseline + index))
                .add_column("Id", rea_jackcess::DataType::int32));
        table_names.push_back("AceGrowth" + std::to_string(baseline + index));
    }
    {
        auto database = Database::open(path);
        check(growth_table_count() == table_names.size(),
              "reopening did not find all ACE tables after MSysObjects page growth");
        for (const auto& name : table_names) {
            check(find_table(database, name).columns().size() == 1,
                  "a created ACE table is missing after MSysObjects page growth");
        }
    }

    const auto file = rea_jackcess::detail::PageFile::open(path);
    const auto catalog = rea_jackcess::detail::read_table_schema_catalog(file);
    const auto system_table = std::find_if(catalog.tables.begin(), catalog.tables.end(), [](const auto& table) {
        return table.name == "MSysObjects";
    });
    check(system_table != catalog.tables.end(), "the ACE system catalog has no MSysObjects definition");
    const auto declaration_map_type = [&](const rea_jackcess::detail::UsageMapReference& reference) {
        const auto page = file.read_page(reference.page_number);
        const auto parsed = rea_jackcess::detail::parse_data_page(file, reference.page_number, page);
        check(reference.row_number < parsed.rows.size() && !parsed.rows[reference.row_number].deleted &&
                  !parsed.rows[reference.row_number].bytes.empty(),
              "an ACE usage map declaration row is invalid");
        return parsed.rows[reference.row_number].bytes.front();
    };
    const auto owned_pages = rea_jackcess::detail::read_usage_map_pages(file, system_table->definition.owned_pages);
    check(owned_pages.size() >= 3,
          "creating many ACE tables did not allocate multiple MSysObjects data pages");
    std::uint64_t live_catalog_rows = 0;
    for (const auto page_number : owned_pages) {
        const auto page = file.read_page(page_number);
        check(page[0] == static_cast<std::uint8_t>(rea_jackcess::detail::PageType::data) &&
                  rea_jackcess::detail::read_u32(page, 4) == system_table->definition_page_number,
              "MSysObjects owns an ACE page with the wrong page type or table definition");
        const auto parsed = rea_jackcess::detail::parse_data_page(file, page_number, page);
        for (const auto& row : parsed.rows) {
            if (!row.deleted) {
                ++live_catalog_rows;
            }
        }
    }
    check(live_catalog_rows == system_table->definition.row_count,
          "ACE MSysObjects row count differs from its owned data pages");
    if (table_count >= 400) {
        check(declaration_map_type(system_table->definition.owned_pages) == 1,
              "the ACE MSysObjects owned-page map did not promote to reference bitmaps");
    }
    const auto validate_system_index = [&](const char* name, bool expect_split, bool expect_reference_map) {
        const auto named = std::find_if(system_table->definition.indexes.begin(),
                                        system_table->definition.indexes.end(),
                                        [&](const auto& index) { return index.name == name; });
        check(named != system_table->definition.indexes.end() &&
                  named->index_data_number < system_table->definition.physical_indexes.size(),
              "ACE MSysObjects has no usable requested physical index");
        const auto& physical = system_table->definition.physical_indexes[named->index_data_number];
        if (expect_split) {
            const auto root = file.read_page(physical.root_page_number);
            check(root[26] > 0 &&
                      root[0] == static_cast<std::uint8_t>(rea_jackcess::detail::PageType::index_node),
                  "ACE catalog growth did not split a system index root into a B-tree node");
            check(rea_jackcess::detail::read_usage_map_pages(file, physical.owned_pages).size() > 1,
                  "the ACE system index owned-page map does not include split index pages");
        }
        if (expect_reference_map) {
            check(declaration_map_type(physical.owned_pages) == 1,
                  "an ACE system index owned-page map did not promote to reference bitmaps");
        }
    };
    if (table_count >= 200) {
        validate_system_index("ParentIdName", true, table_count >= 600);
    }
    if (table_count >= 600) {
        validate_system_index("Id", true, true);
    }
}

int run_growth(const std::filesystem::path& fixture, const char* profile) {
    if (profile == std::string("growth200")) {
        run_create_growth(fixture, 200);
    } else {
        run_create_growth(fixture, 600);
    }
    return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc != 3) {
        std::cerr << "usage: ace_write_test <fixture.accdb> <v2016|v2010|v2007|int64|v2019|create|"
                     "growth200|growth|extras|props|props_reject|reject>\n";
        return 2;
    }
    const std::filesystem::path fixture = argv[1];
    if (!std::filesystem::exists(fixture)) {
        std::cout << "ACE fixture is missing: " << fixture << '\n';
        return 77;
    }
    try {
        const std::string profile = argv[2];
        if (profile == "create") {
            run_create(fixture);
        } else if (profile == "growth200" || profile == "growth") {
            run_growth(fixture, argv[2]);
        } else if (profile == "extras") {
            run_extras(fixture);
        } else if (profile == "props") {
            run_properties(fixture);
        } else if (profile == "reject") {
            run_reject(fixture);
        } else if (profile == "props_reject") {
            run_properties_reject(fixture);
        } else {
            run(fixture, profile);
        }
        std::cout << "ACE write (" << argv[2] << ") tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ACE write (" << argv[2] << ") tests failed: " << error.what() << '\n';
        return 1;
    }
}

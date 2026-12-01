#include "table_catalog.hpp"

#include "property_map.hpp"
#include "system_catalog.hpp"
#include "../format/jet_format.hpp"
#include "../index/index_cursor.hpp"
#include "../value/unicode_case.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <string>

namespace rea_jackcess::detail {
namespace {

constexpr std::int16_t table_object_type = 1;
constexpr std::int16_t linked_odbc_object_type = 4;
constexpr std::int16_t linked_table_object_type = 6;
constexpr std::uint32_t system_object_flags = 0x80000002u;
constexpr std::uint32_t hidden_object_flags = 0x08u;
constexpr std::uint8_t system_table_type = 0x53;
constexpr std::uint8_t user_table_type = 0x4e;

void add_error(TableSchemaCatalog& catalog,
               const std::string& name,
               const std::string& message,
               std::optional<std::uint64_t> page_number = std::nullopt) {
    catalog.errors.push_back({name, message, page_number});
}

using CatalogRowLocation = std::pair<std::uint64_t, std::uint16_t>;

// Access enumerates rows from the first MSysObjects index, then inserts names into separate
// case-insensitive user/system sets. Mark only the first row for each name as listed. Using row
// locations avoids decoding the index's compressed composite keys and preserves index traversal
// order for names that compare equal in Java.
std::optional<std::set<CatalogRowLocation>> listed_catalog_rows(
    const PageFile& file,
    const TableDefinition& catalog,
    const std::vector<SystemCatalogObject>& objects) {
    if (catalog.physical_indexes.empty() || catalog.physical_indexes.front().root_page_number == 0) {
        return std::nullopt;
    }

    const auto tables_container = std::find_if(objects.begin(), objects.end(), [](const auto& object) {
        return object.type == 3 && object.name == "Tables";
    });
    if (tables_container == objects.end() || !tables_container->id) {
        return std::nullopt;
    }

    try {
        IndexEntryCursor cursor(file, "MSysObjects", 2, catalog.physical_indexes.front().root_page_number);
        std::map<CatalogRowLocation, const SystemCatalogObject*> objects_by_location;
        for (const auto& object : objects) {
            objects_by_location.emplace(CatalogRowLocation{object.page_number, object.row_number}, &object);
        }

        std::set<CatalogRowLocation> rows;
        std::vector<std::string> user_names;
        std::vector<std::string> system_names;
        while (const auto entry = cursor.next_entry()) {
            const CatalogRowLocation location{entry->row.page_number, entry->row.row_number};
            const auto object = objects_by_location.find(location);
            if (object == objects_by_location.end() || object->second->parent_id != tables_container->id ||
                object->second->type != table_object_type || !object->second->name) {
                continue;
            }

            const auto flags = object->second->flags.value_or(0);
            const bool is_system = (static_cast<std::uint32_t>(flags) & system_object_flags) != 0;
            auto& names = is_system ? system_names : user_names;
            const bool name_seen = std::any_of(names.begin(), names.end(), [&](const auto& name) {
                return java_string_equals_ignore_case_utf8(name, *object->second->name);
            });
            if (!name_seen) {
                names.push_back(*object->second->name);
                rows.insert(location);
            }
        }
        return rows;
    } catch (const DatabaseError&) {
        return std::nullopt;
    }
}

}

TableSchemaCatalog read_table_schema_catalog(const PageFile& file) {
    const bool jet3 = file.format().version == EngineVersion::jet3;
    if (!has_jet4_page_layout(file.format().version) && !jet3) {
        throw DatabaseError(DatabaseErrorCode::unsupported_version,
                            "Table schema enumeration requested for an unsupported engine version",
                            file.path());
    }

    const auto system_catalog = read_table_definition(file, 2);
    const auto objects = read_system_catalog_objects(file, system_catalog);
    const auto catalog_listed_rows = listed_catalog_rows(file, system_catalog, objects);
    TableSchemaCatalog result;
    for (const auto& object : objects) {
        if (!object.type || (*object.type != table_object_type &&
                             *object.type != linked_odbc_object_type &&
                             *object.type != linked_table_object_type)) {
            continue;
        }
        const std::string name = object.name.value_or("<unnamed>");
        if (*object.type == linked_odbc_object_type || *object.type == linked_table_object_type) {
            add_error(result, name, "Linked table schema is not available in the local database file");
            continue;
        }
        if (!object.id || *object.id <= 0 || static_cast<std::uint64_t>(*object.id) >= file.page_count()) {
            add_error(result, name, "Table definition page is missing or outside the database", 2);
            continue;
        }

        try {
            auto definition = read_table_definition(file, static_cast<std::uint64_t>(*object.id));
            // Jet3 property maps have a different layout; nullability and defaults stay unknown.
            if (object.property_column_present && !jet3) {
                definition.column_properties_available = true;
                if (object.property_error) {
                    add_error(result, name, *object.property_error, object.property_error_page);
                } else {
                    definition.table_validation_rule = read_text_property(
                        file, name, object.page_number, object.row_number,
                        object.property_bytes.value_or(std::vector<std::uint8_t>{}), "ValidationRule");
                    definition.table_validation_text = read_text_property(
                        file, name, object.page_number, object.row_number,
                        object.property_bytes.value_or(std::vector<std::uint8_t>{}), "ValidationText");
                    std::vector<std::string> column_names;
                    column_names.reserve(definition.columns.size());
                    for (const auto& column : definition.columns) {
                        column_names.push_back(column.name);
                    }
                    try {
                        const std::vector<bool> nullable = read_column_nullability(
                            file,
                            name,
                            object.page_number,
                            object.row_number,
                            column_names,
                            object.property_bytes.value_or(std::vector<std::uint8_t>{}));
                        const auto calculated_result_types = read_calculated_column_result_types(
                            file,
                            name,
                            object.page_number,
                            object.row_number,
                            column_names,
                            object.property_bytes.value_or(std::vector<std::uint8_t>{}));
                        const auto property = [&](std::string_view property_name) {
                            return read_column_text_properties(file, name, object.page_number, object.row_number,
                                                               column_names, object.property_bytes.value_or(
                                                                   std::vector<std::uint8_t>{}), property_name);
                        };
                        auto defaults = property("DefaultValue");
                        auto rules = property("ValidationRule");
                        auto messages = property("ValidationText");
                        auto expressions = property("Expression");
                        for (std::size_t index = 0; index < definition.columns.size(); ++index) {
                            definition.columns[index].nullable = nullable[index];
                            if (definition.columns[index].calculated) {
                                definition.columns[index].calculated_result_type = calculated_result_types[index];
                                definition.columns[index].calculated_expression = std::move(expressions[index]);
                            }
                            definition.columns[index].default_expression = std::move(defaults[index]);
                            definition.columns[index].validation_rule = std::move(rules[index]);
                            definition.columns[index].validation_text = std::move(messages[index]);
                        }
                    } catch (const DatabaseError& error) {
                        add_error(result, name, error.what(), error.page_number());
                    }
                }
            }
            const bool is_system_object = object.flags &&
                                          (static_cast<std::uint32_t>(*object.flags) & system_object_flags) != 0;
            const bool is_user_table = definition.table_type == user_table_type && !is_system_object;
            std::string object_type = "TABLE";
            if (definition.table_type == system_table_type || is_system_object) {
                object_type = "SYSTEM_TABLE";
            } else if (!is_user_table) {
                add_error(result, name, "Table definition has an unknown table type", *object.id);
            }
            const bool is_hidden = object.flags &&
                                   (static_cast<std::uint32_t>(*object.flags) & hidden_object_flags) != 0;
            const bool is_listed = !catalog_listed_rows ||
                                   catalog_listed_rows->count({object.page_number, object.row_number}) != 0;
            result.tables.push_back({
                name,
                static_cast<std::uint64_t>(*object.id),
                std::move(object_type),
                is_user_table,
                is_listed,
                false,
                is_hidden,
                std::move(definition),
            });
        } catch (const DatabaseError& error) {
            add_error(result, name, error.what(), error.page_number());
        }
    }
    return result;
}

}

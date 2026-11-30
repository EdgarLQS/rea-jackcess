#include "table_catalog.hpp"

#include "property_map.hpp"
#include "system_catalog.hpp"
#include "../format/jet_format.hpp"
#include "../index/index_cursor.hpp"
#include "../value/text_codec.hpp"

#include <algorithm>
#include <optional>
#include <string_view>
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

// `entry` is the ascending (ParentId, Name) key of the catalog row as the index cursor returns it:
// two 0x7F start flags, {ParentId, offset}, then the name's collation meta-text whose first byte is
// 0x7F for a non-empty text or 0x00 for an empty one.
std::optional<std::string_view> catalog_entry_text(const std::vector<std::uint8_t>& entry) {
    constexpr std::size_t text_offset = 10;  // 2 start flags + ParentId + offset + text start flag
    if (entry.size() < text_offset) {
        return std::nullopt;
    }
    const bool printable = entry[text_offset - 1] == 0x7f;
    std::string_view text(reinterpret_cast<const char*>(entry.data() + text_offset), entry.size() - text_offset);
    if (!printable) {
        const auto nul = text.find('\0');
        text = nul == std::string_view::npos ? std::string_view{} : text.substr(0, nul);
    }
    return text;
}

// UTF-16 code-unit order over a UTF-8 text, matching Jackcess' String comparisons.
int compare_utf8_units(std::string_view left, std::string_view right) {
    std::u16string left_units;
    std::u16string right_units;
    try {
        left_units = utf8_to_utf16(left, left.size(), "Catalog name exceeds its UTF-16 limit");
        right_units = utf8_to_utf16(right, right.size(), "Catalog name exceeds its UTF-16 limit");
    } catch (const std::invalid_argument&) {
        return 0;
    }
    const auto result = left_units.compare(right_units);
    return result < 0 ? -1 : result > 0 ? 1 : 0;
}

// Access lists an object only when the (ParentId, Name) index lookup returns a row that carries
// exactly the requested name. Table enumeration searches the index from its start, so a name whose
// sort key extends past its own end (a longer text) can pull a row listed under a different name;
// that row is not this object. The scan stops at the first entry at or past the probe: a row whose
// own key is not the probe (for example because its case folding or length differs) is not listed.
// When the index is missing or carries no key for the object's name, there is no listing information
// and the object is treated as listed, so only the enumeration result is affected by this probe,
// never the readability of the table.
bool listed_in_catalog_index(const PageFile& file,
                             const TableDefinition& catalog,
                             std::int32_t id,
                             const std::string& name) {
    if (name.empty() || catalog.physical_indexes.empty()) {
        return true;
    }
    // The ascending (ParentId, Name) key: two 0x7F start flags, then the four-byte ParentId, the
    // four-byte {text offset, common prefix} pair and the name's collation meta-text.
    constexpr std::size_t parent_id_offset = 2;
    constexpr std::size_t name_offset_offset = parent_id_offset + 4;
    constexpr std::size_t text_offset = parent_id_offset + 8;
    try {
        IndexEntryCursor cursor(file, "MSysObjects", 2, catalog.physical_indexes.front().root_page_number,
                                std::nullopt, std::nullopt, false);
        for (auto entry = cursor.next_entry(); entry; entry = cursor.next_entry()) {
            const auto& stored = entry->key;
            if (stored.size() <= text_offset) {
                continue;
            }
            const std::uint32_t stored_id = static_cast<std::uint32_t>(stored[parent_id_offset]) |
                                            (static_cast<std::uint32_t>(stored[parent_id_offset + 1]) << 8U) |
                                            (static_cast<std::uint32_t>(stored[parent_id_offset + 2]) << 16U) |
                                            (static_cast<std::uint32_t>(stored[parent_id_offset + 3]) << 24U);

            if (static_cast<std::int32_t>(stored_id) != id) {
                continue;
            }

            // A non-zero offset means the stored text differs from the probe; only a zero offset
            // makes the stored text start with the probe itself.
            if (stored[name_offset_offset] != 0 || stored[name_offset_offset + 1] != 0) {
                return false;
            }
            const auto text = catalog_entry_text(stored);
            return text && compare_utf8_units(*text, name) == 0;
        }
    } catch (const DatabaseError&) {
        return true;
    }
    // The object is opened from the catalog row that carries this name, so a missing index key is
    // treated like a missing index.
    return true;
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
                        for (std::size_t index = 0; index < definition.columns.size(); ++index) {
                            definition.columns[index].nullable = nullable[index];
                            if (definition.columns[index].calculated) {
                                definition.columns[index].calculated_result_type = calculated_result_types[index];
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
            const bool is_listed = object.parent_id.has_value()
                                       ? listed_in_catalog_index(file, system_catalog, *object.id, name)
                                       : true;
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

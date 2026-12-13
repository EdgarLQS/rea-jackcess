#include "catalog/property_map.hpp"
#include "catalog/system_catalog.hpp"
#include "catalog/table_definition.hpp"
#include "catalog/usage_map.hpp"
#include "format/jet_format.hpp"
#include "page/page_writer.hpp"
#include "write/jet4_index_entry.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/row/errors.hpp"
#include "write/row/table_layout.hpp"

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>

namespace rea_jackcess::detail {

TableDefinition read_current_table_definition(const PageFile& file,
                                              const ReadableTableSchema& table) {
    const TableDefinition& cached_definition = table.definition;
    TableDefinition definition = read_table_definition(file, table.definition_page_number);
    if (definition.row_count != cached_definition.row_count) {
        throw_table_error(DatabaseErrorCode::io_error,
                          file,
                          table.name,
                          "Table row count changed outside this writable handle",
                          table.definition_page_number);
    }
    if (definition.columns.size() != cached_definition.columns.size()) {
        throw_table_error(DatabaseErrorCode::io_error,
                          file,
                          table.name,
                          "Table schema changed outside this writable handle",
                          table.definition_page_number);
    }
    const auto same_usage_map_reference = [](const std::optional<UsageMapReference>& left,
                                             const std::optional<UsageMapReference>& right) {
        return left.has_value() == right.has_value() &&
               (!left || (left->row_number == right->row_number && left->page_number == right->page_number));
    };
    for (std::size_t index = 0; index < definition.columns.size(); ++index) {
        auto& column = definition.columns[index];
        const auto& cached_column = cached_definition.columns[index];
        if (column.name != cached_column.name || column.column_number != cached_column.column_number ||
            column.variable_table_index != cached_column.variable_table_index ||
            column.column_id != cached_column.column_id || column.type != cached_column.type ||
            column.precision != cached_column.precision || column.scale != cached_column.scale ||
            column.flags != cached_column.flags || column.extended_flags != cached_column.extended_flags ||
            column.fixed_data_offset != cached_column.fixed_data_offset || column.length != cached_column.length ||
            !same_usage_map_reference(column.long_value_owned_pages, cached_column.long_value_owned_pages) ||
            !same_usage_map_reference(column.long_value_free_space_pages, cached_column.long_value_free_space_pages)) {
            throw_table_error(DatabaseErrorCode::io_error,
                              file,
                              table.name,
                              "Table schema changed outside this writable handle",
                              table.definition_page_number);
        }
        column.nullable = cached_column.nullable;
        column.default_expression = cached_column.default_expression;
        column.validation_rule = cached_column.validation_rule;
        column.validation_text = cached_column.validation_text;
        column.calculated_expression = cached_column.calculated_expression;
    }
    definition.table_validation_rule = cached_definition.table_validation_rule;
    definition.table_validation_text = cached_definition.table_validation_text;
    return definition;
}

void validate_local_table(const PageFile& file,
                          const ReadableTableSchema& table,
                          const TableDefinition& definition,
                          bool allow_catalog_table,
                          bool allow_flat_table,
                          bool allow_complex) {
    if (!has_jet4_page_layout(file.format().version) || file.format().page_size != 4096) {
        unsupported_table_write(file, table.name, "Row modification requires a Jet4/ACE 4 KB page database");
    }
    if (table.is_linked ||
        (!table.is_user_table && !allow_catalog_table && !allow_flat_table)) {
        unsupported_table_write(file, table.name, "Rows can only be modified in local user tables");
    }
    // Calculated columns are rejected for row writes (their stored results need expression
    // evaluation this library does not perform). Complex (0x12) columns are writable as a raw int32
    // foreign key or NULL; BIG_BINARY (0x11) as variable binary; EXT_DATE_TIME (0x14) as dates.
    (void)allow_complex;
    // Calculated columns are evaluated from their Expression (when present); columns whose
    // expression could not be read are left NULL rather than rejected.
    if (file.format().version == EngineVersion::jet4) {
        const TableDefinition system_definition = read_table_definition(file, 2);
        const auto objects = read_system_catalog_objects(file, system_definition, std::string_view{"MSysDb"});
        const auto database_properties = std::find_if(objects.begin(), objects.end(), [](const auto& object) {
            return object.type && *object.type == 2 && object.name && *object.name == "MSysDb";
        });
        if (database_properties == objects.end()) {
            unsupported_table_write(file,
                                    table.name,
                                    "Row modification requires a database identified as Jet4 V2000");
        }
        if (database_properties->property_error) {
            DatabaseErrorContext context;
            context.table_name = table.name;
            context.row_number = database_properties->row_number;
            throw DatabaseError(DatabaseErrorCode::corrupted_file,
                                *database_properties->property_error,
                                file.path(),
                                database_properties->property_error_page,
                                std::move(context));
        }
        const auto access_version = database_properties->property_bytes
                                        ? read_text_property(file,
                                                             "MSysDb",
                                                             database_properties->page_number,
                                                             database_properties->row_number,
                                                             *database_properties->property_bytes,
                                                             "AccessVersion")
                                        : std::nullopt;
        // V2000 templates carry AccessVersion 08.50 and V2003 templates 09.50. Files written by
        // third-party Jet4 drivers (ArcGIS, for example) may carry no AccessVersion property at
        // all; they still use the Jet4 layout already validated above, so only a known-but-foreign
        // marker is rejected.
        if (access_version && *access_version != "08.50" && *access_version != "09.50") {
            unsupported_table_write(file,
                                    table.name,
                                    "Row modification currently supports Jet4 V2000/V2003 markers and Jet4 files without an AccessVersion property");
        }
    }
    for (const auto& physical : definition.physical_indexes) {
        if (physical.columns.empty() || physical.root_page_number == 0) {
            unsupported_table_write(file, table.name, "Index has no columns or root page");
        }
        for (const auto& indexed_column : physical.columns) {
            if (indexed_column.column_number >= definition.columns.size()) {
                throw_table_error(DatabaseErrorCode::corrupted_file, file, table.name,
                                  "Index references a column outside the table definition");
            }
            if (!jet4_index_key_supported(definition.columns[indexed_column.column_number])) {
                unsupported_table_write(file, table.name,
                                        "Row modification cannot encode this index column type or text sort order");
            }
        }
    }
}

}  // namespace rea_jackcess::detail

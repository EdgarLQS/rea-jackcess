#include "catalog/row_reader.hpp"
#include "catalog/table_definition.hpp"
#include "index/index_cursor.hpp"
#include "page/page_writer.hpp"
#include "write/index/encode_key.hpp"
#include "write/index/index_updater.hpp"
#include "write/jet4_fixed_type.hpp"
#include "write/jet4_global_usage_map.hpp"
#include "write/jet4_index_entry.hpp"
#include "write/jet4_relationship_creator.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/jet4_variable_type.hpp"
#include "write/row/data_pages.hpp"
#include "write/row/errors.hpp"
#include "write/row/table_layout.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace rea_jackcess::detail {

Jet4StagedPages stage_jet4_index(const PageFile& file, const ReadableTableSchema& table,
                                 const TableDefinition& definition, PhysicalIndexDefinition& physical,
                                 bool primary) {
    for (const auto& indexed : physical.columns) {
        if (indexed.column_number >= definition.columns.size() ||
            definition.columns[indexed.column_number].column_number != indexed.column_number ||
            !jet4_index_key_supported(definition.columns[indexed.column_number])) {
            unsupported_table_write(file, table.name, "Cannot encode a column in the new index");
        }
    }
    Jet4StagedPages staged;
    auto& pages = staged.pages;
    auto& appended = staged.appended;
    std::vector<Jet4IndexEntry> entries;
    TableRowReader reader(file, table.name, definition);
    while (const auto row = reader.next()) {
        auto key = encode_row_index_key(file, table, definition, physical, row->columns, &*row);
        if (includes_new_index_key(file, table.name, physical, primary, key)) {
            entries.push_back({std::move(key.bytes), static_cast<std::uint32_t>(row->page_number),
                               static_cast<std::uint8_t>(row->row_number), 0,
                               key.null_count == physical.columns.size()});
        }
    }
    const auto declaration_page_number = file.page_count();
    auto tree = build_jet4_index(file, table.definition_page_number, declaration_page_number + 1,
                                 entries, primary || (physical.flags & index_unique_flag) != 0);
    physical.root_page_number = static_cast<std::uint32_t>(tree.appended_pages.front());
    physical.unique_entry_count = static_cast<std::uint32_t>(tree.distinct_key_delta);
    physical.owned_pages = {0, static_cast<std::uint32_t>(declaration_page_number)};
    auto declaration = new_data_page(file.format().page_size, 0);
    append_row_to_page(declaration, std::vector<std::uint8_t>(69, 0));
    pages.emplace(declaration_page_number, std::move(declaration));
    for (auto& page : tree.pages) {
        pages.emplace(page.page_number, std::move(page.bytes));
    }
    appended.push_back(declaration_page_number);
    appended.insert(appended.end(), tree.appended_pages.begin(), tree.appended_pages.end());
    UsageBitmapAllocation usage_bitmaps{declaration_page_number + appended.size(), {}};
    const std::set<std::uint64_t> index_pages(tree.appended_pages.begin(), tree.appended_pages.end());
    update_usage_map_row(file, table.name, pages, physical.owned_pages,
                         index_pages, {}, false, &usage_bitmaps);
    appended.insert(appended.end(), usage_bitmaps.pages.begin(), usage_bitmaps.pages.end());
    const auto global_pages = mark_global_pages_allocated(file, pages, appended);
    appended.insert(appended.end(), global_pages.begin(), global_pages.end());
    return staged;
}

TableDefinition add_jet4_index(Jet4WriteContext& context, std::size_t table_index, const IndexBuilder& index) {
    const auto& table = context.schema.tables.at(table_index);
    if (!context.writable) {
        unsupported_table_write(context.file, table.name, "Index creation requires a writable database");
    }
    if (!context.write_state_valid) {
        throw_table_error(DatabaseErrorCode::io_error, context.file, table.name,
                          "Database write state is invalid after a previous write failure");
    }
    const auto file = PageFile::open(context.file.path());
    if (file.page_count() != context.file.page_count()) {
        throw_table_error(DatabaseErrorCode::io_error, file, table.name,
                          "Database file size changed outside this writable handle");
    }
    auto definition = read_current_table_definition(file, table);
    validate_local_table(file, table, definition);
    const auto same_name = [](const std::string& lhs, const std::string& rhs) {
        const auto lower_ascii = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; };
        return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
                          [&](char a, char b) { return lower_ascii(a) == lower_ascii(b); });
    };
    if (index.name().empty() || index.name().size() > 64 ||
        !std::all_of(index.name().begin(), index.name().end(), [](unsigned char c) {
            return c >= 0x20 && c < 0x7f;
        })) {
        unsupported_table_write(file, table.name, "Index name must be printable ASCII and at most 64 characters");
    }
    if (index.columns().empty() || index.columns().size() > 10) {
        unsupported_table_write(file, table.name, "An index needs between one and ten columns");
    }

    LogicalIndexDefinition logical{};
    logical.name = index.name();
    logical.type = index.primary_key() ? primary_index_type : 0;
    logical.referenced_index_number = -1;
    logical.index_data_number = definition.physical_index_count;
    for (const auto& existing : definition.indexes) {
        if (same_name(existing.name, index.name()) ||
            (index.primary_key() && existing.type == primary_index_type)) {
            unsupported_table_write(file, table.name, "Index name or primary key already exists");
        }
        logical.index_number = std::max(logical.index_number, existing.index_number + 1);
    }

    PhysicalIndexDefinition physical{};
    physical.flags = static_cast<std::uint8_t>((index.unique() ? index_unique_flag : 0) |
                                              (index.required() ? index_required_flag : 0) |
                                              (index.ignore_nulls() ? index_ignore_nulls_flag : 0));
    std::set<std::uint16_t> seen_columns;
    for (const auto& indexed : index.columns()) {
        const auto column = std::find_if(definition.columns.begin(), definition.columns.end(),
                                         [&](const auto& candidate) {
            return same_name(candidate.name, indexed.name);
        });
        if (column == definition.columns.end() || !jet4_index_key_supported(*column) ||
            !seen_columns.insert(column->column_number).second) {
            unsupported_table_write(file, table.name, "Unknown, duplicate or unsupported index column");
        }
        if (column->column_number != static_cast<std::size_t>(column - definition.columns.begin())) {
            unsupported_table_write(file, table.name, "Index creation requires contiguous column numbers");
        }
        physical.columns.push_back({column->column_number, indexed.ascending});
    }

    const PhysicalIndexDefinition* added_physical = &physical;
    for (std::size_t number = 0; number < definition.physical_indexes.size(); ++number) {
        const auto& existing = definition.physical_indexes[number];
        if (existing.flags == physical.flags && existing.extended_flags == 0 &&
            std::equal(existing.columns.begin(), existing.columns.end(),
                       physical.columns.begin(), physical.columns.end(), [](const auto& lhs, const auto& rhs) {
                return lhs.column_number == rhs.column_number && lhs.ascending == rhs.ascending;
            })) {
            logical.index_data_number = static_cast<std::uint32_t>(number);
            added_physical = nullptr;
            break;
        }
    }
    auto staged = added_physical
        ? stage_jet4_index(file, table, definition, physical, index.primary_key())
        : Jet4StagedPages{};
    auto definition_write = definition_with_added_jet4_index(
        file, table, definition, logical, added_physical,
        file.page_count() + staged.appended.size());
    stage_definition_write(file, staged, std::move(definition_write));
    write_jet4_schema_pages(context, file, table.name, staged, {});
    auto updated = read_current_table_definition(context.file, table);
    updated.column_properties_available = table.definition.column_properties_available;
    return updated;
}

TableDefinition add_jet4_column(Jet4WriteContext& context, std::size_t table_index,
                                const ColumnBuilder& column) {
    const auto& table = context.schema.tables.at(table_index);
    if (!context.writable) {
        unsupported_table_write(context.file, table.name, "Column creation requires a writable database");
    }
    if (!context.write_state_valid) {
        throw_table_error(DatabaseErrorCode::io_error, context.file, table.name,
                          "Database write state is invalid after a previous write failure");
    }
    const auto file = PageFile::open(context.file.path());
    if (file.page_count() != context.file.page_count()) {
        throw_table_error(DatabaseErrorCode::io_error, file, table.name,
                          "Database file size changed outside this writable handle");
    }
    auto definition = read_current_table_definition(file, table);
    validate_local_table(file, table, definition);

    const auto same_name = [](const std::string& lhs, const std::string& rhs) {
        const auto lower_ascii = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; };
        return lhs.size() == rhs.size() &&
               std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
                          [&](char a, char b) { return lower_ascii(a) == lower_ascii(b); });
    };
    if (column.name().empty() || column.name().size() > 64 ||
        !std::all_of(column.name().begin(), column.name().end(), [](unsigned char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                   c == '_' || c == ' ';
        }) || column.name().front() == ' ' || column.name().back() == ' ') {
        unsupported_table_write(file, table.name,
                                "Column names currently support 1-64 ASCII letters, digits, spaces, and underscores");
    }
    for (const auto& existing : definition.columns) {
        if (same_name(existing.name, column.name())) {
            unsupported_table_write(file, table.name, "A column with this name already exists");
        }
    }
    const bool boolean_column = jet4_is_boolean_type(column.type());
    const auto* fixed_type = jet4_fixed_type(column.type());
    const auto* variable_type = jet4_variable_type(column.type());
    if (!boolean_column && (fixed_type == nullptr) == (variable_type == nullptr)) {
        unsupported_table_write(file, table.name,
                                "Adding a column supports BOOLEAN, fixed integral/float, TEXT, BINARY and NUMERIC columns only");
    }
    if (column.type() == DataType::numeric) {
        const auto precision = column.precision().value_or(18);
        const auto scale = column.scale().value_or(0);
        if (precision < 1 || precision > 28) {
            unsupported_table_write(file, table.name, "A NUMERIC precision must be between 1 and 28");
        }
        if (scale > 28) {
            unsupported_table_write(file, table.name, "A NUMERIC scale must be between 0 and 28");
        }
    }
    if (column.text_sort_order() && column.type() != DataType::text &&
        column.type() != DataType::memo) {
        unsupported_table_write(file, table.name, "A text sort order can only be set on TEXT or MEMO columns");
    }
    if (column.type() == DataType::int64 && file.format().version == EngineVersion::jet4) {
        unsupported_table_write(file, table.name,
                                "LONG LONG columns are ACE-only and cannot be added to a Jet4 V2000/V2003 file");
    }
    if (column.auto_number()) {
        // Jackcess only allows one AutoNumber column per type and a single new one here.
        if (column.type() != DataType::int32) {
            unsupported_table_write(file, table.name, "Only LONG columns can be AutoNumber columns");
        }
        for (const auto& existing : definition.columns) {
            if ((existing.flags & auto_number_column_flag) != 0 && existing.type == jet4_long_type_code) {
                unsupported_table_write(file, table.name,
                                        "A table can only have one LONG AutoNumber column");
            }
        }
    }
    // The current row layout must be dense; otherwise fixed offsets or variable indexes cannot be
    // computed without rewriting existing rows, which this slice does not do.
    if (definition.maximum_column_count != definition.columns.size() ||
        definition.column_count != definition.columns.size()) {
        unsupported_table_write(file, table.name,
                                "Adding a column requires a dense table definition without deleted columns");
    }

    Jet4ColumnPlacement placement{};
    // Holds the selector-page edit when a MEMO/OLE column appends usage-map rows.
    std::map<std::uint64_t, std::vector<std::uint8_t>> selector_page_updates;
    placement.column_number = static_cast<std::uint16_t>(definition.columns.size());
    std::uint16_t max_id = 0;
    std::uint64_t fixed_size = 0;
    std::uint16_t max_variable_index = 0;
    for (const auto& existing : definition.columns) {
        max_id = std::max(max_id, existing.column_id);
        if ((existing.flags & 0x01) != 0 && !jet4_is_boolean_type(existing.type)) {
            fixed_size = std::max<std::uint64_t>(fixed_size,
                                                 static_cast<std::uint64_t>(existing.fixed_data_offset) + existing.length);
        }
        if ((existing.flags & 0x01) == 0) {
            max_variable_index = std::max<std::uint16_t>(
                max_variable_index, static_cast<std::uint16_t>(existing.variable_table_index + 1));
        }
    }
    placement.column_id = static_cast<std::uint16_t>(max_id + 1);
    placement.precision = column.precision().value_or(18);
    placement.scale = column.scale().value_or(0);
    if (column.text_sort_order()) {
        placement.text_sort_order = Jet4TextSortOrder{column.text_sort_order()->lcid,
                                                      static_cast<std::uint8_t>(column.text_sort_order()->version)};
    }
    if (boolean_column) {
        placement.type_code = jet4_boolean_type_code;
        placement.flags = 0x03;
        placement.length = 1;
        placement.fixed_data_offset = 0;
    } else if (fixed_type != nullptr) {
        if (fixed_size + fixed_type->byte_size > std::numeric_limits<std::uint16_t>::max()) {
            unsupported_table_write(file, table.name, "Table fixed data layout exceeds the format limit");
        }
        placement.type_code = fixed_type->jet_type_code;
        placement.flags = static_cast<std::uint8_t>(0x03 | (column.auto_number() ? 0x04 : 0x00));
        placement.length = fixed_type->byte_size;
        placement.fixed_data_offset = static_cast<std::uint16_t>(fixed_size);
    } else {
        placement.type_code = variable_type->jet_type_code;
        placement.flags = 0x02;
        placement.length = variable_type->maximum_byte_size;
        placement.variable_table_index = max_variable_index;
        if (column.type() == DataType::numeric) {
            placement.length = 17;
        }
        if (jet4_is_long_value_type(column.type())) {
            // MEMO/OLE columns keep their payload in LVAL pages and add two usage-map rows on the
            // table's selector page. Reject when that page has no room rather than corrupt it.
            placement.length = 0;
            std::vector<std::uint8_t> row_numbers;
            if (!append_empty_usage_map_rows(file, table.name, selector_page_updates,
                                             definition.owned_pages.page_number, 2, row_numbers)) {
                unsupported_table_write(file, table.name,
                                        "Usage-map selector page has no room for a new MEMO/OLE column");
            }
            Jet4ColumnPlacement::LongValueUsageMap map;
            map.owned_row_number = row_numbers.at(0);
            map.owned_page_number = static_cast<std::uint32_t>(definition.owned_pages.page_number);
            map.free_row_number = row_numbers.at(1);
            map.free_page_number = static_cast<std::uint32_t>(definition.owned_pages.page_number);
            placement.long_value_usage_map = map;
        }
    }

    auto write = definition_with_added_jet4_column(file, table, definition, placement, column.name(),
                                                   file.page_count());
    Jet4StagedPages staged;
    for (auto& update : selector_page_updates) {
        staged.pages.insert_or_assign(update.first, std::move(update.second));
    }
    stage_definition_write(file, staged, std::move(write));
    write_jet4_schema_pages(context, file, table.name, staged, {});
    auto updated = read_table_definition(context.file, table.definition_page_number);
    updated.column_properties_available = table.definition.column_properties_available;
    return updated;
}

}  // namespace rea_jackcess::detail

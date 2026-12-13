#include "catalog/table_definition.hpp"
#include "catalog/usage_map.hpp"
#include "page/page_writer.hpp"
#include "util/little_endian.hpp"
#include "value/jet4_value.hpp"
#include "write/constraint/foreign_keys.hpp"
#include "write/constraint/validation.hpp"
#include "write/index/encode_key.hpp"
#include "write/index/index_updater.hpp"
#include "write/jet4_global_usage_map.hpp"
#include "write/jet4_index_entry.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/row/data_pages.hpp"
#include "write/row/errors.hpp"
#include "write/row/long_values.hpp"
#include "write/row/row_encoder.hpp"
#include "write/row/table_layout.hpp"
#include "write/transaction/write_pages.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>
#include <variant>
#include <vector>

namespace rea_jackcess::detail {

static std::vector<RowId> append_rows_impl(Jet4WriteContext& context,
                                   std::size_t table_index,
                                   const std::vector<std::vector<Value>>& input_rows,
                                   bool allow_catalog_table) {
    if (input_rows.empty()) {
        return {};
    }
    if (!context.writable) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Database was opened read-only; reopen it in read-write mode to insert rows",
                            context.file.path());
    }
    std::lock_guard<std::recursive_mutex> write_lock(context.write_mutex);
    if (!context.write_state_valid) {
        throw DatabaseError(DatabaseErrorCode::io_error,
                            "Database write state is invalid after a previous write failure; reopen and inspect the file",
                            context.file.path());
    }
    if (table_index >= context.schema.tables.size()) {
        throw std::out_of_range("Table schema index is outside the database catalog");
    }
    const auto& table = context.schema.tables[table_index];
    try {
        const std::filesystem::path path = context.file.path();
        const PageFile file = PageFile::open(path);
        if (file.page_count() != context.file.page_count()) {
            throw_table_error(DatabaseErrorCode::io_error,
                              file,
                              table.name,
                              "Database file size changed outside this writable handle");
        }
        TableDefinition definition = read_current_table_definition(file, table);
        validate_local_table(file, table, definition, allow_catalog_table);
        if (definition.owned_pages.page_number == 0 || definition.free_space_pages.page_number == 0 ||
            definition.owned_pages.page_number != definition.free_space_pages.page_number) {
            unsupported_table_write(file,
                                    table.name,
                                    "Row insertion currently requires the table usage maps to share one declaration page");
        }
        const bool has_calculated = !allow_catalog_table &&
            std::any_of(definition.columns.begin(), definition.columns.end(),
                        [](const auto& column) { return column.calculated && column.calculated_expression; });
        const bool has_defaults = !allow_catalog_table &&
            std::any_of(definition.columns.begin(), definition.columns.end(),
                        [](const auto& column) { return column.default_expression.has_value(); });
        const bool has_validators = !allow_catalog_table && has_column_validators(context, table_index);
        std::vector<std::size_t> auto_number_columns;
        std::vector<std::size_t> complex_columns;
        if (!allow_catalog_table) {
            for (std::size_t index = 0; index < definition.columns.size(); ++index) {
                const auto& column = definition.columns[index];
                if ((column.flags & auto_number_column_flag) == 0) {
                    continue;
                }
                // ACE complex columns use the shared complex-type counter (table header offset 28),
                // not the LONG AutoNumber counter, and can coexist with a LONG AutoNumber column.
                if (column.type == 0x12 && file.format().version != EngineVersion::jet4) {
                    complex_columns.push_back(index);
                } else {
                    auto_number_columns.push_back(index);
                }
            }
        }
        const bool honor_explicit_auto_numbers =
            context.allow_auto_number_insert != nullptr &&
            table_index < context.allow_auto_number_insert->size() &&
            (*context.allow_auto_number_insert)[table_index];
        const auto definition_header = file.read_page(table.definition_page_number);
        std::int32_t next_auto_number = 0;
        if (!auto_number_columns.empty()) {
            next_auto_number = static_cast<std::int32_t>(read_u32(definition_header, next_auto_number_offset));
        }
        std::int32_t next_complex_number = 0;
        if (!complex_columns.empty()) {
            next_complex_number = static_cast<std::int32_t>(read_u32(definition_header, next_complex_number_offset));
        }
        std::optional<std::vector<std::vector<Value>>> resolved_rows;
        if (has_defaults || has_validators || has_calculated || !auto_number_columns.empty() || !complex_columns.empty()) {
            resolved_rows = input_rows;
            for (auto& row : *resolved_rows) {
                if (row.size() > definition.columns.size()) {
                    throw std::invalid_argument("Row value count exceeds table column count");
                }
                row.resize(definition.columns.size());
                if (has_defaults) {
                    for (std::size_t i = 0; i < row.size(); ++i) {
                        const auto& column = definition.columns[i];
                        if (column.default_expression && std::holds_alternative<std::monostate>(row[i])) {
                            row[i] = evaluate_column_default(file, table, column);
                        }
                    }
                }
                for (const std::size_t auto_column : auto_number_columns) {
                    const auto& cell = row[auto_column];
                    if (honor_explicit_auto_numbers && std::holds_alternative<std::int32_t>(cell)) {
                        const auto explicit_value = std::get<std::int32_t>(cell);
                        if (explicit_value > next_auto_number) {
                            next_auto_number = explicit_value;
                        }
                        row[auto_column] = explicit_value;
                    } else {
                        if (next_auto_number == std::numeric_limits<std::int32_t>::max()) {
                            unsupported_table_write(file, table.name, "AutoNumber counter is exhausted");
                        }
                        ++next_auto_number;
                        row[auto_column] = next_auto_number;
                    }
                }
                for (const std::size_t complex_column : complex_columns) {
                    const auto& cell = row[complex_column];
                    if (honor_explicit_auto_numbers && std::holds_alternative<std::int32_t>(cell)) {
                        const auto explicit_value = std::get<std::int32_t>(cell);
                        if (explicit_value > next_complex_number) {
                            next_complex_number = explicit_value;
                        }
                        row[complex_column] = explicit_value;
                    } else {
                        if (next_complex_number == std::numeric_limits<std::int32_t>::max()) {
                            unsupported_table_write(file, table.name, "Complex-type AutoNumber counter is exhausted");
                        }
                        ++next_complex_number;
                        row[complex_column] = next_complex_number;
                    }
                }
                if (has_calculated) {
                    for (std::size_t i = 0; i < definition.columns.size(); ++i) {
                        if (definition.columns[i].calculated && definition.columns[i].calculated_expression) {
                            row[i] = BlobValue{encode_calculated_cell(file, table, definition.columns[i], row)};
                        }
                    }
                }
                if (has_validators) {
                    apply_column_validators(context, table_index, row);
                }
            }
        }
        const auto& rows = resolved_rows ? *resolved_rows : input_rows;
        if (rows.size() > std::numeric_limits<std::uint32_t>::max() - definition.row_count) {
            unsupported_table_write(file, table.name, "Table row count would exceed Jet4 limits");
        }

        const bool catalog_object = allow_catalog_table && table.definition_page_number == 2;
        const bool access_catalog = allow_catalog_table && table.name == "MSysACEs";
        const auto fixed_data_size = fixed_row_data_size(file, table, definition,
                                                         catalog_object || access_catalog);
        std::vector<EncodedRow> encoded_rows;
        encoded_rows.reserve(rows.size());
        for (const auto& row : rows) {
            encoded_rows.push_back(encode_row(file, table, definition, row, fixed_data_size,
                                              nullptr, nullptr, catalog_object));
            validate_column_rules(file, table, definition, row);
            validate_table_rule(file, table, definition, row);
            validate_foreign_keys(file, context.schema, table, definition, nullptr, &row);
        }
        const std::uint64_t maximum_row_size =
            file.format().page_size - data_page_row_directory_offset - 2;
        for (const auto& encoded_row : encoded_rows) {
            if (encoded_row.bytes.size() > maximum_row_size) {
                unsupported_table_write(file, table.name, "Encoded row does not fit on a Jet4 data page");
            }
        }
        LongValuePageSet long_value_pages = allocate_long_value_pages(file,
                                                                      table.name,
                                                                      definition,
                                                                      encoded_rows,
                                                                      file.page_count());
        if (catalog_object) {
            // MSysObjects.Database may use legacy LVAL storage without a column usage map.
            for (const auto& column : definition.columns) {
                if (column.name == "Database" && !column.long_value_owned_pages &&
                    !column.long_value_free_space_pages) {
                    long_value_pages.pages_by_column.erase(column.column_number);
                }
            }
        }
        const auto largest_row = std::max_element(encoded_rows.begin(), encoded_rows.end(), [](const auto& left,
                                                                                              const auto& right) {
            return left.bytes.size() < right.bytes.size();
        });
        const std::size_t largest_row_size = largest_row->bytes.size();

        const auto owned_page_list = read_usage_map_pages(file, definition.owned_pages);
        const auto free_page_list = read_usage_map_pages(file, definition.free_space_pages);
        const std::set<std::uint64_t> owned_pages(owned_page_list.begin(), owned_page_list.end());
        std::set<std::uint64_t> free_pages(free_page_list.begin(), free_page_list.end());
        std::set<std::uint64_t> removed_free_pages;
        std::map<std::uint64_t, std::vector<std::uint8_t>> data_pages;
        std::vector<std::uint64_t> appended_page_numbers;
        for (const auto& page : long_value_pages.pages) {
            data_pages.emplace(page.first, page.second);
        }
        appended_page_numbers.insert(appended_page_numbers.end(),
                                     long_value_pages.appended_pages.begin(),
                                     long_value_pages.appended_pages.end());
        std::vector<std::uint64_t> appended_data_page_numbers;
        std::uint64_t next_page_number = long_value_pages.next_page_number;
        std::optional<std::uint64_t> active_page_number;

        for (auto iterator = free_page_list.rbegin(); iterator != free_page_list.rend(); ++iterator) {
            const std::uint64_t page_number = *iterator;
            if (owned_pages.find(page_number) == owned_pages.end()) {
                throw_table_error(DatabaseErrorCode::corrupted_file,
                                  file,
                                  table.name,
                                  "Free-space map references a page not owned by the table",
                                  page_number);
            }
            auto page = file.read_page(page_number);
            validate_data_page(file, table.name, page_number, table.definition_page_number, page);
            if (!row_fits_on_data_page(file, table.name, page, largest_row_size)) {
                free_pages.erase(page_number);
                removed_free_pages.insert(page_number);
                continue;
            }
            data_pages.emplace(page_number, std::move(page));
            active_page_number = page_number;
            break;
        }

        std::vector<RowId> row_ids;
        row_ids.reserve(encoded_rows.size());
        for (const auto& row : encoded_rows) {
            if (!active_page_number ||
                !row_fits_on_data_page(file, table.name, data_pages.at(*active_page_number), row.bytes.size())) {
                if (active_page_number) {
                    free_pages.erase(*active_page_number);
                    removed_free_pages.insert(*active_page_number);
                }
                if (next_page_number >= 0x1000000) {
                    unsupported_table_write(file, table.name, "Jet4 data page exceeds the three-byte page reference limit");
                }
                const std::uint64_t page_number = next_page_number++;
                data_pages.emplace(page_number,
                                   new_data_page(file.format().page_size, table.definition_page_number));
                appended_page_numbers.push_back(page_number);
                appended_data_page_numbers.push_back(page_number);
                active_page_number = page_number;
            }

            auto& page = data_pages.at(*active_page_number);
            const std::uint16_t row_number = append_row_to_page(page, row.bytes);
            row_ids.push_back({*active_page_number, row_number});
            if (row_fits_on_data_page(file, table.name, page, row.bytes.size())) {
                free_pages.insert(*active_page_number);
                removed_free_pages.erase(*active_page_number);
            } else {
                free_pages.erase(*active_page_number);
                removed_free_pages.insert(*active_page_number);
            }
        }

        std::map<std::uint64_t, std::vector<std::uint8_t>> index_pages;
        std::vector<std::vector<std::uint64_t>> appended_pages_by_index(
            definition.physical_indexes.size());
        std::vector<std::uint64_t> appended_index_pages;
        std::vector<std::int64_t> index_entry_increments(definition.physical_indexes.size(), 0);
        // Index pages are appended after the long-value and data pages, so the allocator starts
        // at the first page number the data pages did not take.
        std::uint64_t next_index_page_number = next_page_number;
        for (std::size_t physical_index = 0;
             physical_index < definition.physical_indexes.size();
             ++physical_index) {
            const auto& physical = definition.physical_indexes[physical_index];
            const bool primary = is_primary_index(definition, physical_index);
            // One call per index keeps a single page view for the whole batch; applying keys one
            // by one would re-read the same leaf from disk and drop the earlier entries.
            std::vector<Jet4IndexEntry> entries;
            entries.reserve(rows.size());
            for (std::size_t row_index = 0; row_index < rows.size(); ++row_index) {
                auto key = encode_row_index_key(file, table, definition, physical, rows[row_index]);
                if (!includes_new_index_key(file, table.name, physical, primary, key)) {
                    continue;
                }
                entries.push_back({std::move(key.bytes),
                                   static_cast<std::uint32_t>(row_ids[row_index].page_number),
                                   static_cast<std::uint8_t>(row_ids[row_index].row_number),
                                   0, key.null_count == physical.columns.size()});
            }
            auto applied = apply_jet4_index_changes(file,
                                                    table.name,
                                                    table.definition_page_number,
                                                    physical.root_page_number,
                                                    next_index_page_number,
                                                    {},
                                                    entries,
                                                    true,
                                                    primary || (physical.flags & index_unique_flag) != 0);
            next_index_page_number += applied.appended_pages.size();
            for (auto& page : applied.pages) {
                index_pages[page.page_number] = std::move(page.bytes);
            }
            appended_pages_by_index[physical_index].insert(
                appended_pages_by_index[physical_index].end(),
                applied.appended_pages.begin(),
                applied.appended_pages.end());
            appended_index_pages.insert(appended_index_pages.end(),
                                        applied.appended_pages.begin(),
                                        applied.appended_pages.end());
            index_entry_increments[physical_index] += applied.distinct_key_delta;
        }

        UsageBitmapAllocation usage_bitmaps{next_index_page_number, {}};
        // Each index owns the pages of its tree through its own usage-map row.
        for (std::size_t physical_index = 0;
             physical_index < appended_pages_by_index.size();
             ++physical_index) {
            if (appended_pages_by_index[physical_index].empty()) {
                continue;
            }
            const auto& physical = definition.physical_indexes[physical_index];
            const std::set<std::uint64_t> added(appended_pages_by_index[physical_index].begin(),
                                                appended_pages_by_index[physical_index].end());

            update_usage_map_row(file, table.name, data_pages, physical.owned_pages, added, {},
                                 false, &usage_bitmaps);
        }

        std::vector<std::uint64_t> newly_free_pages;
        for (const std::uint64_t page_number : appended_data_page_numbers) {
            if (free_pages.find(page_number) != free_pages.end()) {
                newly_free_pages.push_back(page_number);
            }
        }
        std::set<std::uint64_t> new_owned_pages(appended_data_page_numbers.begin(),
                                                appended_data_page_numbers.end());
        std::set<std::uint64_t> add_free_pages(newly_free_pages.begin(), newly_free_pages.end());

        update_usage_map_row(file, table.name, data_pages, definition.owned_pages, new_owned_pages, {},
                             true, &usage_bitmaps);
        update_usage_map_row(file, table.name, data_pages, definition.free_space_pages, add_free_pages,
                             removed_free_pages, false, &usage_bitmaps);
        update_long_value_usage_maps(file,
                                     table.name,
                                     definition,
                                     long_value_pages.pages_by_column,
                                     long_value_pages.full_pages_by_column,
                                     data_pages,
                                     usage_bitmaps);

        auto updated_definition_page = file.read_page(table.definition_page_number);
        write_u32(updated_definition_page,
                  16,
                  definition.row_count + static_cast<std::uint32_t>(rows.size()));
        if (!auto_number_columns.empty()) {
            write_u32(updated_definition_page,
                      next_auto_number_offset,
                      static_cast<std::uint32_t>(next_auto_number));
        }
        if (!complex_columns.empty()) {
            write_u32(updated_definition_page,
                      next_complex_number_offset,
                      static_cast<std::uint32_t>(next_complex_number));
        }
        for (std::size_t physical_index = 0;
             physical_index < definition.physical_indexes.size();
             ++physical_index) {
            const std::uint64_t count_offset = 63 + physical_index * 12 + 4;
            const std::int64_t next_count =
                static_cast<std::int64_t>(
                    definition.physical_indexes[physical_index].unique_entry_count) +
                index_entry_increments[physical_index];
            if (next_count < 0) {
                throw_table_error(DatabaseErrorCode::corrupted_file,
                                  file,
                                  table.name,
                                  "Index entry count would become negative",
                                  table.definition_page_number);
            }
            write_u32(updated_definition_page,
                      count_offset,
                      static_cast<std::uint32_t>(next_count));
        }
        std::vector<std::uint64_t> all_appended_pages = appended_page_numbers;
        all_appended_pages.insert(all_appended_pages.end(),
                                  appended_index_pages.begin(),
                                  appended_index_pages.end());
        all_appended_pages.insert(all_appended_pages.end(), usage_bitmaps.pages.begin(), usage_bitmaps.pages.end());
        const auto global_bitmap_pages = mark_global_pages_allocated(file, data_pages, all_appended_pages);

        write_pages_and_refresh(context,
                                file,
                                table.name,
                                std::nullopt,
                                std::nullopt,
                                [&](PageFileWriter& writer) {
                                    for (const std::uint64_t page_number : appended_page_numbers) {
                                        if (writer.append_page(data_pages.at(page_number)) != page_number) {
                                            throw_table_error(DatabaseErrorCode::io_error,
                                                              file,
                                                              table.name,
                                                              "Row data page was appended at an unexpected page number",
                                                              page_number);
                                        }
                                    }
                                    for (const std::uint64_t page_number : appended_index_pages) {
                                        if (writer.append_page(index_pages.at(page_number)) != page_number) {
                                            throw_table_error(DatabaseErrorCode::io_error,
                                                              file,
                                                              table.name,
                                                              "Index page was appended at an unexpected page number",
                                                              page_number);
                                        }
                                    }
                                    append_usage_bitmap_pages(writer, data_pages, usage_bitmaps.pages);
                                    append_usage_bitmap_pages(writer, data_pages, global_bitmap_pages);
                                    for (const auto& entry : data_pages) {
                                        if (entry.first < file.page_count()) {
                                            writer.write_page(entry.first, entry.second);
                                        }
                                    }
                                    for (const auto& index_page : index_pages) {
                                        if (index_page.first < file.page_count()) {
                                            writer.write_page(index_page.first, index_page.second);
                                        }
                                    }
                                    writer.write_page(table.definition_page_number, updated_definition_page);
                                });
        context.schema.tables[table_index].definition.row_count =
            definition.row_count + static_cast<std::uint32_t>(rows.size());
        return row_ids;
    } catch (const DatabaseError& error) {
        rethrow_with_table_context(context.file, table.name, error);
    }
}

std::vector<RowId> append_jet4_rows(Jet4WriteContext& context,
                                    std::size_t table_index,
                                    const std::vector<std::vector<Value>>& rows) {
    return append_rows_impl(context, table_index, rows, false);
}

std::vector<RowId> append_jet4_catalog_rows(Jet4WriteContext& context,
                                            std::size_t table_index,
                                            const std::vector<std::vector<Value>>& rows) {
    return append_rows_impl(context, table_index, rows, true);
}

}  // namespace rea_jackcess::detail

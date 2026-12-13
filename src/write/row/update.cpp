#include "catalog/row_reader.hpp"
#include "catalog/table_definition.hpp"
#include "catalog/usage_map.hpp"
#include "page/data_page.hpp"
#include "page/page_writer.hpp"
#include "util/little_endian.hpp"
#include "write/constraint/foreign_keys.hpp"
#include "write/constraint/validation.hpp"
#include "write/index/index_updater.hpp"
#include "write/jet4_global_usage_map.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/row/data_pages.hpp"
#include "write/row/errors.hpp"
#include "write/row/long_values.hpp"
#include "write/row/row_encoder.hpp"
#include "write/row/table_layout.hpp"
#include "write/row/update.hpp"
#include "write/transaction/write_pages.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace rea_jackcess::detail {

void update_jet4_row_impl(Jet4WriteContext& context,
                          std::size_t table_index,
                          RowId row_id,
                          const std::vector<Value>& values,
                          CascadeSeed& seed,
                          const std::vector<std::uint8_t>* property_bytes,
                          bool allow_complex) {
    if (!context.writable) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Database was opened read-only; reopen it in read-write mode to update rows",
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
        const TableDefinition definition = read_current_table_definition(file, table);
        validate_local_table(file, table, definition, property_bytes != nullptr, false, allow_complex);
        const std::uint64_t fixed_data_size =
            fixed_row_data_size(file, table, definition, property_bytes != nullptr);

        if (row_id.page_number >= file.page_count()) {
            throw_row_error(DatabaseErrorCode::page_out_of_range,
                            file,
                            table.name,
                            row_id,
                            "RowId page is outside the database");
        }
        const auto owned_page_list = read_usage_map_pages(file, definition.owned_pages);
        const std::set<std::uint64_t> owned_pages(owned_page_list.begin(), owned_page_list.end());
        if (owned_pages.find(row_id.page_number) == owned_pages.end()) {
            throw_row_error(DatabaseErrorCode::unsupported_operation,
                            file,
                            table.name,
                            row_id,
                            "RowId page is not owned by this table");
        }

        const PhysicalRowLocation final_row = locate_final_row(file, table, definition, owned_pages, row_id);
        TableRowReader row_reader(file, table.name, definition);
        const EncodedTableRow old_row = row_reader.read_at(row_id.page_number, row_id.row_number);
        std::optional<std::vector<Value>> validated_values;
        if (!property_bytes && has_column_validators(context, table_index)) {
            validated_values = values;
            apply_column_validators(context, table_index, *validated_values);
        }
        std::optional<std::vector<Value>> auto_number_values;
        if (!property_bytes &&
            std::any_of(definition.columns.begin(), definition.columns.end(), [](const auto& column) {
                return (column.flags & auto_number_column_flag) != 0;
            })) {
            // AutoNumber values are immutable during updates: restore the stored value regardless
            // of what the caller passed, so the counter and existing keys stay consistent.
            auto_number_values = validated_values ? *validated_values : values;
            const auto old_values = decode_row_values(file, table, definition, old_row);
            const std::size_t count = std::min(auto_number_values->size(), old_values.size());
            for (std::size_t index = 0; index < count; ++index) {
                if ((definition.columns[index].flags & auto_number_column_flag) != 0) {
                    (*auto_number_values)[index] = old_values[index];
                }
            }
        }
        const auto& effective_values = auto_number_values
                                           ? *auto_number_values
                                           : (validated_values ? *validated_values : values);
        std::optional<std::uint16_t> legacy_property_column;
        if (property_bytes) {
            const auto column = std::find_if(definition.columns.begin(), definition.columns.end(),
                                            [](const auto& item) {
                return item.name == "LvProp" && item.type == 0x0b && (item.flags & 1) == 0;
            });
            if (column == definition.columns.end() || property_bytes->size() > long_value_length_mask) {
                unsupported_table_write(file, table.name, "Property update exceeds supported LvProp storage");
            }
            if (!column->long_value_owned_pages && !column->long_value_free_space_pages) {
                legacy_property_column = column->column_number;
            }
            for (const auto& index : definition.physical_indexes) {
                if (std::any_of(index.columns.begin(), index.columns.end(), [&](const auto& indexed) {
                        return indexed.column_number == column->column_number;
                    })) {
                    unsupported_table_write(file, table.name, "Cannot update indexed catalog properties");
                }
            }
        } else {
            seed.capture(decode_row_values(file, table, definition, old_row));
            validate_foreign_keys(file, context.schema, table, definition, &old_row, &effective_values);
        }
        auto encoded_row = encode_row(file, table, definition, effective_values, fixed_data_size,
                                      property_bytes ? &old_row : nullptr, property_bytes);
        if (!property_bytes) {
            validate_column_rules(file, table, definition, effective_values);
            validate_table_rule(file, table, definition, effective_values);
        }
        const std::uint64_t maximum_row_size =
            file.format().page_size - data_page_row_directory_offset - 2;
        if (encoded_row.bytes.size() > maximum_row_size) {
            throw_row_error(DatabaseErrorCode::unsupported_operation,
                            file,
                            table.name,
                            row_id,
                            "Encoded row does not fit on a Jet4 data page");
        }
        LongValuePageSet long_value_pages = allocate_long_value_pages(file,
                                                                      table.name,
                                                                      definition,
                                                                      encoded_row,
                                                                      file.page_count());
        if (legacy_property_column) {
            // Jet4 catalogs may use the legacy LVAL layout without column usage maps.
            // The allocated pages remain tracked by the global usage map.
            long_value_pages.pages_by_column.erase(*legacy_property_column);
        }
        Jet4IndexPageUpdates index_updates;
        if (!property_bytes) {
            maintain_index_key_change(file,
                                      table,
                                      definition,
                                      index_updates,
                                      old_row,
                                      row_id,
                                      &effective_values);
        }
        const auto merge_index_updates =
            [&](std::map<std::uint64_t, std::vector<std::uint8_t>>& pages) {
                for (auto& entry : index_updates.pages) {
                    pages[entry.first] = std::move(entry.second);
                }
                apply_index_count_deltas(file,
                                         table.name,
                                         table.definition_page_number,
                                         definition,
                                         index_updates,
                                         pages);
            };
        if (encoded_row.bytes.size() == final_row.row.bytes.size()) {
            auto final_page = file.read_page(final_row.page_number);
            const DataPage final_data_page = validate_data_page(file,
                                                               table.name,
                                                               final_row.page_number,
                                                               table.definition_page_number,
                                                               final_page);
            if (final_row.row_number >= final_data_page.rows.size() ||
                final_data_page.rows[final_row.row_number].bytes.size() != encoded_row.bytes.size()) {
                throw_row_error(DatabaseErrorCode::corrupted_file,
                                file,
                                table.name,
                                row_id,
                                "Resolved row data changed during update validation");
            }
            const auto& current_row = final_data_page.rows[final_row.row_number];
            std::copy(encoded_row.bytes.begin(),
                      encoded_row.bytes.end(),
                      final_page.begin() + static_cast<std::ptrdiff_t>(current_row.start_offset));

            std::map<std::uint64_t, std::vector<std::uint8_t>> updated_pages;
            updated_pages.emplace(final_row.page_number, std::move(final_page));
            UsageBitmapAllocation usage_bitmaps{long_value_pages.next_page_number, {}};
            merge_index_updates(updated_pages);
            update_long_value_usage_maps(file,
                                         table.name,
                                         definition,
                                         long_value_pages.pages_by_column,
                                         long_value_pages.full_pages_by_column,
                                         updated_pages,
                                         usage_bitmaps);
            std::vector<std::uint64_t> appended_page_numbers(long_value_pages.appended_pages.begin(),
                                                            long_value_pages.appended_pages.end());
            appended_page_numbers.insert(appended_page_numbers.end(), usage_bitmaps.pages.begin(), usage_bitmaps.pages.end());
            const auto global_bitmap_pages = mark_global_pages_allocated(file, updated_pages, appended_page_numbers);
            release_unreferenced_long_value_pages(file,
                                                  table.name,
                                                  definition,
                                                  row_id,
                                                  old_row,
                                                  &encoded_row.bytes,
                                                  long_value_pages.pages,
                                                  updated_pages);

            write_pages_and_refresh(context,
                                    file,
                                    table.name,
                                    row_id.row_number,
                                    row_id.page_number,
                                    [&](PageFileWriter& writer) {
                                        for (const auto& page : long_value_pages.pages) {
                                            if (long_value_pages.appended_pages.count(page.first) == 0) {
                                                writer.write_page(page.first, page.second);
                                                continue;
                                            }
                                            if (writer.append_page(page.second) != page.first) {
                                                throw_table_error(DatabaseErrorCode::io_error,
                                                                  file,
                                                                  table.name,
                                                                  "Long-value page was appended at an unexpected page number",
                                                                  page.first);
                                            }
                                        }
                                        append_usage_bitmap_pages(writer, updated_pages, usage_bitmaps.pages);
                                        append_usage_bitmap_pages(writer, updated_pages, global_bitmap_pages);
                                        for (const auto& page : updated_pages) {
                                            if (page.first < file.page_count()) {
                                                writer.write_page(page.first, page.second);
                                            }
                                        }
                                    });
            return;
        }

        if (encoded_row.bytes.size() < final_row.row.bytes.size()) {
            auto final_page = file.read_page(final_row.page_number);
            const DataPage final_data_page = validate_data_page(file,
                                                               table.name,
                                                               final_row.page_number,
                                                               table.definition_page_number,
                                                               final_page);
            if (final_row.row_number >= final_data_page.rows.size() ||
                final_data_page.rows[final_row.row_number].bytes.size() != final_row.row.bytes.size()) {
                throw_row_error(DatabaseErrorCode::corrupted_file,
                                file,
                                table.name,
                                row_id,
                                "Resolved row data changed during shrink validation");
            }

            std::map<std::uint64_t, std::vector<std::uint8_t>> updated_pages;
            updated_pages.emplace(final_row.page_number,
                                  compact_data_page_with_row_replacement(file,
                                                                        table.name,
                                                                        final_page,
                                                                        final_data_page,
                                                                        final_row.row_number,
                                                                        encoded_row.bytes));

            UsageBitmapAllocation usage_bitmaps{long_value_pages.next_page_number, {}};
            merge_index_updates(updated_pages);
            const auto free_page_list = read_usage_map_pages(file, definition.free_space_pages);
            const std::set<std::uint64_t> free_pages(free_page_list.begin(), free_page_list.end());
            if (free_pages.find(final_row.page_number) == free_pages.end() &&
                row_fits_on_data_page(file,
                                      table.name,
                                      updated_pages.at(final_row.page_number),
                                      encoded_row.bytes.size())) {
                const std::set<std::uint64_t> newly_free_pages{final_row.page_number};
                update_usage_map_row(file,
                                     table.name,
                                     updated_pages,
                                     definition.free_space_pages,
                                     newly_free_pages,
                                     {},
                                     true,
                                     &usage_bitmaps);
            }
            update_long_value_usage_maps(file,
                                         table.name,
                                         definition,
                                         long_value_pages.pages_by_column,
                                         long_value_pages.full_pages_by_column,
                                         updated_pages,
                                         usage_bitmaps);
            std::vector<std::uint64_t> appended_page_numbers(long_value_pages.appended_pages.begin(),
                                                            long_value_pages.appended_pages.end());
            appended_page_numbers.insert(appended_page_numbers.end(), usage_bitmaps.pages.begin(), usage_bitmaps.pages.end());
            const auto global_bitmap_pages = mark_global_pages_allocated(file, updated_pages, appended_page_numbers);
            release_unreferenced_long_value_pages(file,
                                                  table.name,
                                                  definition,
                                                  row_id,
                                                  old_row,
                                                  &encoded_row.bytes,
                                                  long_value_pages.pages,
                                                  updated_pages);

            write_pages_and_refresh(context,
                                    file,
                                    table.name,
                                    row_id.row_number,
                                    row_id.page_number,
                                    [&](PageFileWriter& writer) {
                                        for (const auto& page : long_value_pages.pages) {
                                            if (long_value_pages.appended_pages.count(page.first) == 0) {
                                                writer.write_page(page.first, page.second);
                                                continue;
                                            }
                                            if (writer.append_page(page.second) != page.first) {
                                                throw_table_error(DatabaseErrorCode::io_error,
                                                                  file,
                                                                  table.name,
                                                                  "Long-value page was appended at an unexpected page number",
                                                                  page.first);
                                            }
                                        }
                                        append_usage_bitmap_pages(writer, updated_pages, usage_bitmaps.pages);
                                        append_usage_bitmap_pages(writer, updated_pages, global_bitmap_pages);
                                        for (const auto& entry : updated_pages) {
                                            if (entry.first < file.page_count()) {
                                                writer.write_page(entry.first, entry.second);
                                            }
                                        }
                                    });
            return;
        }

        if (definition.owned_pages.page_number == 0 || definition.free_space_pages.page_number == 0 ||
            definition.owned_pages.page_number != definition.free_space_pages.page_number) {
            unsupported_table_write(file,
                                    table.name,
                                    "Overflow row allocation requires table usage maps to share one declaration page");
        }

        auto header_page = file.read_page(row_id.page_number);
        const DataPage header_data_page = validate_data_page(file,
                                                            table.name,
                                                            row_id.page_number,
                                                            table.definition_page_number,
                                                            header_page);
        if (row_id.row_number >= header_data_page.rows.size()) {
            throw_row_error(DatabaseErrorCode::page_out_of_range,
                            file,
                            table.name,
                            row_id,
                            "RowId row is outside its data page");
        }
        const DataPageRow header_row = header_data_page.rows[row_id.row_number];
        if (header_row.bytes.size() < 4) {
            throw_row_error(DatabaseErrorCode::unsupported_operation,
                            file,
                            table.name,
                            row_id,
                            "Row header is too small to store an overflow pointer");
        }

        std::map<std::uint64_t, std::vector<std::uint8_t>> updated_pages;
        updated_pages.emplace(row_id.page_number, std::move(header_page));
        const auto free_page_list = read_usage_map_pages(file, definition.free_space_pages);
        std::optional<std::uint64_t> overflow_page_number;
        for (auto iterator = free_page_list.rbegin(); iterator != free_page_list.rend(); ++iterator) {
            const std::uint64_t candidate_page_number = *iterator;
            if (owned_pages.find(candidate_page_number) == owned_pages.end()) {
                throw_table_error(DatabaseErrorCode::corrupted_file,
                                  file,
                                  table.name,
                                  "Free-space map references a page not owned by the table",
                                  candidate_page_number);
            }

            const auto existing_page = updated_pages.find(candidate_page_number);
            auto candidate_page = existing_page == updated_pages.end()
                                      ? file.read_page(candidate_page_number)
                                      : existing_page->second;
            validate_data_page(file,
                               table.name,
                               candidate_page_number,
                               table.definition_page_number,
                               candidate_page);
            if (!row_fits_on_data_page(file, table.name, candidate_page, encoded_row.bytes.size())) {
                continue;
            }
            if (existing_page == updated_pages.end()) {
                updated_pages.emplace(candidate_page_number, std::move(candidate_page));
            }
            overflow_page_number = candidate_page_number;
            break;
        }

        std::vector<std::uint64_t> appended_data_page_numbers;
        if (!overflow_page_number) {
            const std::uint64_t next_page_number = long_value_pages.next_page_number;
            if (next_page_number >= 0x1000000) {
                unsupported_table_write(file,
                                        table.name,
                                        "Jet4 data page exceeds the three-byte page reference limit");
            }
            overflow_page_number = next_page_number;
            updated_pages.emplace(*overflow_page_number,
                                  new_data_page(file.format().page_size, table.definition_page_number));
            appended_data_page_numbers.push_back(*overflow_page_number);
        }

        auto& overflow_page = updated_pages.at(*overflow_page_number);
        const std::uint16_t overflow_row_number =
            append_row_to_page(overflow_page, encoded_row.bytes, data_page_deleted_row_mask);

        auto& updated_header_page = updated_pages.at(row_id.page_number);
        const std::uint64_t row_location_offset =
            data_page_row_directory_offset + static_cast<std::uint64_t>(row_id.row_number) * 2;
        const std::uint16_t row_location = read_u16(updated_header_page, row_location_offset);
        const std::uint16_t header_offset = static_cast<std::uint16_t>(row_location & data_page_row_offset_mask);
        if (header_offset != header_row.start_offset || header_row.end_offset > updated_header_page.size() ||
            header_row.end_offset - header_offset < 4) {
            throw_row_error(DatabaseErrorCode::corrupted_file,
                            file,
                            table.name,
                            row_id,
                            "Row header bounds cannot hold an overflow pointer");
        }
        if (overflow_row_number > 0xff || *overflow_page_number >= 0x1000000) {
            unsupported_table_write(file, table.name, "Jet4 overflow pointer exceeds its encoded limits");
        }
        updated_header_page[header_offset] = static_cast<std::uint8_t>(overflow_row_number);
        write_u24_le(updated_header_page, header_offset + 1, static_cast<std::uint32_t>(*overflow_page_number));
        std::fill(updated_header_page.begin() + static_cast<std::ptrdiff_t>(header_offset + 4),
                  updated_header_page.begin() + static_cast<std::ptrdiff_t>(header_row.end_offset),
                  0);
        write_u16(updated_header_page,
                  row_location_offset,
                  static_cast<std::uint16_t>(row_location | data_page_overflow_row_mask));

        std::set<std::uint64_t> new_owned_pages(appended_data_page_numbers.begin(),
                                                appended_data_page_numbers.end());
        std::set<std::uint64_t> add_free_pages;
        std::set<std::uint64_t> remove_free_pages;
        const bool more_row_fits = row_fits_on_data_page(file, table.name, overflow_page, encoded_row.bytes.size());
        if (!appended_data_page_numbers.empty() && more_row_fits) {
            add_free_pages.insert(*overflow_page_number);
        } else if (appended_data_page_numbers.empty() && !more_row_fits) {
            remove_free_pages.insert(*overflow_page_number);
        }

        UsageBitmapAllocation usage_bitmaps{long_value_pages.next_page_number + appended_data_page_numbers.size(), {}};
        merge_index_updates(updated_pages);
        update_usage_map_row(file, table.name, updated_pages, definition.owned_pages, new_owned_pages, {},
                             true, &usage_bitmaps);
        update_usage_map_row(file, table.name, updated_pages, definition.free_space_pages, add_free_pages,
                             remove_free_pages, false, &usage_bitmaps);

        update_long_value_usage_maps(file,
                                     table.name,
                                     definition,
                                     long_value_pages.pages_by_column,
                                     long_value_pages.full_pages_by_column,
                                     updated_pages,
                                     usage_bitmaps);
        std::vector<std::uint64_t> appended_page_numbers(long_value_pages.appended_pages.begin(),
                                                         long_value_pages.appended_pages.end());
        appended_page_numbers.insert(appended_page_numbers.end(),
                                     appended_data_page_numbers.begin(),
                                     appended_data_page_numbers.end());
        appended_page_numbers.insert(appended_page_numbers.end(), usage_bitmaps.pages.begin(), usage_bitmaps.pages.end());
        const auto global_bitmap_pages = mark_global_pages_allocated(file, updated_pages, appended_page_numbers);
        release_unreferenced_long_value_pages(file,
                                              table.name,
                                              definition,
                                              row_id,
                                              old_row,
                                              &encoded_row.bytes,
                                              long_value_pages.pages,
                                              updated_pages);

        write_pages_and_refresh(context,
                                file,
                                table.name,
                                row_id.row_number,
                                row_id.page_number,
                                [&](PageFileWriter& writer) {
                                    for (const auto& page : long_value_pages.pages) {
                                        if (long_value_pages.appended_pages.count(page.first) == 0) {
                                            writer.write_page(page.first, page.second);
                                            continue;
                                        }
                                        if (writer.append_page(page.second) != page.first) {
                                            throw_table_error(DatabaseErrorCode::io_error,
                                                              file,
                                                              table.name,
                                                              "Long-value page was appended at an unexpected page number",
                                                              page.first);
                                        }
                                    }
                                    for (const std::uint64_t page_number : appended_data_page_numbers) {
                                        if (writer.append_page(updated_pages.at(page_number)) != page_number) {
                                            throw_table_error(DatabaseErrorCode::io_error,
                                                              file,
                                                              table.name,
                                                              "Overflow data page was appended at an unexpected page number",
                                                              page_number);
                                        }
                                    }
                                    append_usage_bitmap_pages(writer, updated_pages, usage_bitmaps.pages);
                                    append_usage_bitmap_pages(writer, updated_pages, global_bitmap_pages);
                                    for (const auto& entry : updated_pages) {
                                        if (entry.first < file.page_count()) {
                                            writer.write_page(entry.first, entry.second);
                                        }
                                    }
                                });
    } catch (const DatabaseError& error) {
        rethrow_with_table_context(context.file, table.name, error, row_id.row_number);
    }
}

}  // namespace rea_jackcess::detail

#include "catalog/row_reader.hpp"
#include "catalog/table_definition.hpp"
#include "catalog/usage_map.hpp"
#include "index/index_cursor.hpp"
#include "page/data_page.hpp"
#include "page/page_writer.hpp"
#include "util/little_endian.hpp"
#include "write/constraint/foreign_keys.hpp"
#include "write/index/index_updater.hpp"
#include "write/jet4_global_usage_map.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/row/data_pages.hpp"
#include "write/row/errors.hpp"
#include "write/row/long_values.hpp"
#include "write/row/remove.hpp"
#include "write/row/table_layout.hpp"
#include "write/transaction/write_pages.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace rea_jackcess::detail {

void delete_jet4_row_impl(Jet4WriteContext& context,
                          std::size_t table_index,
                          RowId row_id,
                          CascadeSeed& seed) {
    if (!context.writable) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Database was opened read-only; reopen it in read-write mode to delete rows",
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
        const PageFile file = PageFile::open(context.file.path());
        if (file.page_count() != context.file.page_count()) {
            throw_table_error(DatabaseErrorCode::io_error,
                              file,
                              table.name,
                              "Database file size changed outside this writable handle");
        }
        const TableDefinition definition = read_current_table_definition(file, table);
        validate_local_table(file, table, definition);
        if (row_id.page_number >= file.page_count()) {
            throw_row_error(DatabaseErrorCode::page_out_of_range,
                            file,
                            table.name,
                            row_id,
                            "RowId page is outside the database");
        }
        const auto owned_pages = read_usage_map_pages(file, definition.owned_pages);
        if (std::find(owned_pages.begin(), owned_pages.end(), row_id.page_number) == owned_pages.end()) {
            throw_row_error(DatabaseErrorCode::unsupported_operation,
                            file,
                            table.name,
                            row_id,
                            "RowId page is not owned by this table");
        }

        auto page = file.read_page(row_id.page_number);
        const DataPage data_page = validate_data_page(file,
                                                     table.name,
                                                     row_id.page_number,
                                                     table.definition_page_number,
                                                     page);
        if (row_id.row_number >= data_page.rows.size()) {
            throw_row_error(DatabaseErrorCode::page_out_of_range,
                            file,
                            table.name,
                            row_id,
                            "RowId row is outside its data page");
        }
        if (data_page.rows[row_id.row_number].deleted) {
            return;
        }
        if (definition.row_count == 0) {
            throw_table_error(DatabaseErrorCode::corrupted_file,
                              file,
                              table.name,
                              "Table row count is zero while a live row is present",
                              table.definition_page_number);
        }

        TableRowReader row_reader(file, table.name, definition);
        const EncodedTableRow deleted_row = row_reader.read_at(row_id.page_number, row_id.row_number);
        seed.capture(decode_row_values(file, table, definition, deleted_row));
        validate_foreign_keys(file, context.schema, table, definition, &deleted_row, nullptr);

        const std::uint64_t row_location_offset =
            data_page_row_directory_offset + static_cast<std::uint64_t>(row_id.row_number) * 2;
        const std::uint16_t row_location = read_u16(page, row_location_offset);
        write_u16(page,
                  row_location_offset,
                  static_cast<std::uint16_t>(row_location | data_page_deleted_row_mask |
                                             data_page_overflow_row_mask));

        Jet4IndexPageUpdates index_updates;
        maintain_index_key_change(file,
                                  table,
                                  definition,
                                  index_updates,
                                  deleted_row,
                                  row_id,
                                  nullptr);

        std::map<std::uint64_t, std::vector<std::uint8_t>> updated_pages;
        updated_pages.emplace(row_id.page_number, std::move(page));
        for (auto& entry : index_updates.pages) {
            updated_pages[entry.first] = std::move(entry.second);
        }
        auto& updated_definition_page = mutable_page(updated_pages, file, table.definition_page_number);
        write_u32(updated_definition_page, 16, definition.row_count - 1);
        for (const auto& entry : index_updates.count_deltas) {
            if (entry.second == 0 || entry.first >= definition.physical_indexes.size()) {
                continue;
            }
            const std::int64_t next =
                static_cast<std::int64_t>(definition.physical_indexes[entry.first].unique_entry_count) +
                entry.second;
            if (next < 0) {
                throw_table_error(DatabaseErrorCode::corrupted_file,
                                  file,
                                  table.name,
                                  "Index entry count would become negative",
                                  table.definition_page_number);
            }
            write_u32(updated_definition_page,
                      63 + entry.first * 12 + 4,
                      static_cast<std::uint32_t>(next));
        }
        release_unreferenced_long_value_pages(file,
                                              table.name,
                                              definition,
                                              row_id,
                                              deleted_row,
                                              nullptr,
                                              {},
                                              updated_pages);
        write_pages_and_refresh(context,
                                file,
                                table.name,
                                row_id.row_number,
                                row_id.page_number,
                                [&](PageFileWriter& writer) {
                                    for (const auto& entry : updated_pages) {
                                        writer.write_page(entry.first, entry.second);
                                    }
                                });
        context.schema.tables[table_index].definition.row_count = definition.row_count - 1;
    } catch (const DatabaseError& error) {
        rethrow_with_table_context(context.file, table.name, error, row_id.row_number);
    }
}

}  // namespace rea_jackcess::detail

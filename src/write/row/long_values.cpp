#include "page/page_types.hpp"
#include "catalog/row_reader.hpp"
#include "catalog/table_definition.hpp"
#include "catalog/usage_map.hpp"
#include "index/index_cursor.hpp"
#include "page/data_page.hpp"
#include "page/page_writer.hpp"
#include "util/little_endian.hpp"
#include "write/jet4_global_usage_map.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/jet4_variable_type.hpp"
#include "write/row/data_pages.hpp"
#include "write/row/errors.hpp"
#include "write/row/long_values.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace rea_jackcess::detail {

static std::vector<std::uint8_t> new_long_value_page(std::uint32_t page_size) {
    std::vector<std::uint8_t> page(page_size, 0);
    page[0] = static_cast<std::uint8_t>(PageType::data);
    page[1] = 0x01;
    write_u16(page, 2, static_cast<std::uint16_t>(page_size - data_page_row_directory_offset));
    page[4] = 'L';
    page[5] = 'V';
    page[6] = 'A';
    page[7] = 'L';
    write_u16(page, data_page_row_count_offset, 0);
    return page;
}

// Jackcess reuses the highest owned long-value page that is also listed in the
// column's free-space map (see TableImpl.findFreeRowSpace).
static std::vector<std::uint64_t> reusable_long_value_pages(const PageFile& file,
                                                     const ColumnDefinition& column) {
    if (!column.long_value_owned_pages || !column.long_value_free_space_pages) {
        return {};
    }
    const auto owned = read_usage_map_pages(file, *column.long_value_owned_pages);
    const auto free = read_usage_map_pages(file, *column.long_value_free_space_pages);
    std::vector<std::uint64_t> candidates;
    std::set_intersection(owned.begin(),
                          owned.end(),
                          free.begin(),
                          free.end(),
                          std::back_inserter(candidates));
    std::reverse(candidates.begin(), candidates.end());
    return candidates;
}

static void stage_long_value_pages(const PageFile& file,
                            const std::string& table_name,
                            const TableDefinition& definition,
                            EncodedRow& row,
                            LongValuePageSet& result) {
    for (auto& pending : row.pending_long_values) {
        if (pending.bytes.empty() || pending.bytes.size() > long_value_length_mask) {
            throw_table_error(DatabaseErrorCode::corrupted_file,
                              file,
                              table_name,
                              "Pending long-value data has an invalid length");
        }
        const std::size_t chunk_capacity =
            pending.bytes.size() <= jet4_v2000_max_long_value_row_size
                ? pending.bytes.size()
                : jet4_v2000_max_long_value_row_size - long_value_page_pointer_size;
        const std::size_t page_count = pending.bytes.size() <= jet4_v2000_max_long_value_row_size
                                           ? 1
                                           : (pending.bytes.size() + chunk_capacity - 1) / chunk_capacity;
        const bool chained = page_count > 1;
        const std::uint32_t type_flag = chained ? 0 : long_value_other_page_flag;
        const auto write_definition = [&](std::uint64_t page_number, std::uint8_t row_number) {
            if (pending.definition_offset > row.bytes.size() ||
                12 > row.bytes.size() - pending.definition_offset) {
                throw_table_error(DatabaseErrorCode::corrupted_file,
                                  file,
                                  table_name,
                                  "Long-value definition extends beyond its encoded row");
            }
            write_u32(row.bytes,
                      pending.definition_offset,
                      static_cast<std::uint32_t>(pending.bytes.size()) | type_flag);
            row.bytes[pending.definition_offset + 4] = row_number;
            write_u24_le(row.bytes,
                         pending.definition_offset + 5,
                         static_cast<std::uint32_t>(page_number));
            write_u32(row.bytes, pending.definition_offset + 8, 0);
        };

        bool reused_page = false;
        if (!chained) {
            const auto column = std::find_if(definition.columns.begin(),
                                             definition.columns.end(),
                                             [&](const auto& candidate) {
                                                 return candidate.column_number == pending.column_number;
                                             });
            if (column == definition.columns.end() || !jet4_is_long_value_type(column->type)) {
                throw_table_error(DatabaseErrorCode::corrupted_file,
                                  file,
                                  table_name,
                                  "Long-value payload references a non-long-value column");
            }
            for (const std::uint64_t page_number : reusable_long_value_pages(file, *column)) {
                const auto existing = result.pages.find(page_number);
                const std::vector<std::uint8_t> page_bytes =
                    existing != result.pages.end() ? existing->second : file.read_page(page_number);
                if (page_bytes.empty() || page_bytes[0] != static_cast<std::uint8_t>(PageType::data) ||
                    !row_fits_on_data_page(file, table_name, page_bytes, pending.bytes.size())) {
                    continue;
                }
                auto& page = existing != result.pages.end()
                                 ? existing->second
                                 : result.pages.emplace(page_number, std::move(page_bytes)).first->second;
                const std::uint16_t row_number = append_row_to_page(page, pending.bytes);
                result.pages_by_column[pending.column_number].insert(page_number);
                if (!row_fits_on_data_page(file, table_name, page, 1)) {
                    result.full_pages_by_column[pending.column_number].insert(page_number);
                }
                write_definition(page_number, static_cast<std::uint8_t>(row_number));
                reused_page = true;
                break;
            }
        }
        if (reused_page) {
            continue;
        }

        if (result.next_page_number >= 0x1000000 ||
            page_count > 0x1000000 - result.next_page_number) {
            unsupported_table_write(file, table_name, "Jet4 long-value page exceeds the three-byte page reference limit");
        }
        const std::uint64_t first_page = result.next_page_number;
        std::size_t data_offset = 0;
        for (std::size_t page_index = 0; page_index < page_count; ++page_index) {
            const std::uint64_t page_number = first_page + page_index;
            std::vector<std::uint8_t> page = new_long_value_page(file.format().page_size);
            const std::size_t remaining = pending.bytes.size() - data_offset;
            const std::size_t data_size = std::min(chunk_capacity, remaining);
            std::vector<std::uint8_t> row_bytes;
            if (chained) {
                row_bytes.resize(static_cast<std::size_t>(long_value_page_pointer_size), 0);
                if (page_index + 1 < page_count) {
                    row_bytes[0] = 0;
                    write_u24_le(row_bytes, 1, static_cast<std::uint32_t>(page_number + 1));
                }
            }
            row_bytes.insert(row_bytes.end(),
                             pending.bytes.begin() + static_cast<std::ptrdiff_t>(data_offset),
                             pending.bytes.begin() + static_cast<std::ptrdiff_t>(data_offset + data_size));
            if (!row_fits_on_data_page(file, table_name, page, row_bytes.size())) {
                throw_table_error(DatabaseErrorCode::corrupted_file,
                                  file,
                                  table_name,
                                  "Long-value row does not fit on a Jet4 V2000 page",
                                  page_number);
            }
            if (append_row_to_page(page, row_bytes) != 0) {
                throw_table_error(DatabaseErrorCode::corrupted_file,
                                  file,
                                  table_name,
                                  "New long-value page did not start with row zero",
                                  page_number);
            }
            result.pages.emplace(page_number, std::move(page));
            result.appended_pages.insert(page_number);
            result.pages_by_column[pending.column_number].insert(page_number);
            data_offset += data_size;
        }

        if (data_offset != pending.bytes.size()) {
            throw_table_error(DatabaseErrorCode::corrupted_file,
                              file,
                              table_name,
                              "Long-value pages did not contain the declared value length",
                              first_page);
        }
        write_definition(first_page, 0);
        result.next_page_number += page_count;
    }
}

LongValuePageSet allocate_long_value_pages(const PageFile& file,
                                           const std::string& table_name,
                                           const TableDefinition& definition,
                                           EncodedRow& row,
                                           std::uint64_t first_page_number) {
    LongValuePageSet result{{}, {}, {}, {}, first_page_number};
    stage_long_value_pages(file, table_name, definition, row, result);
    return result;
}

LongValuePageSet allocate_long_value_pages(const PageFile& file,
                                           const std::string& table_name,
                                           const TableDefinition& definition,
                                           std::vector<EncodedRow>& rows,
                                           std::uint64_t first_page_number) {
    LongValuePageSet result{{}, {}, {}, {}, first_page_number};
    for (auto& row : rows) {
        stage_long_value_pages(file, table_name, definition, row, result);
    }
    return result;
}

[[noreturn]] static void throw_long_value_reference_error(const PageFile& file,
                                                   const std::string& table_name,
                                                   const EncodedTableRow& row,
                                                   const ColumnDefinition& column,
                                                   const char* message,
                                                   std::optional<std::uint64_t> page_number = std::nullopt) {
    DatabaseErrorContext context;
    context.table_name = table_name;
    context.row_number = row.row_number;
    context.column_number = column.column_number;
    context.column_name = column.name;
    throw DatabaseError(DatabaseErrorCode::corrupted_file,
                        message,
                        file.path(),
                        page_number ? page_number : std::optional<std::uint64_t>(row.page_number),
                        std::move(context));
}

static DataPage read_long_value_reference_page(const PageFile& file,
                                        const std::string& table_name,
                                        const EncodedTableRow& row,
                                        const ColumnDefinition& column,
                                        std::uint64_t page_number,
                                        const std::map<std::uint64_t, std::vector<std::uint8_t>>* staged_pages) {
    try {
        if (staged_pages != nullptr) {
            const auto staged = staged_pages->find(page_number);
            if (staged != staged_pages->end()) {
                return parse_data_page(file, page_number, staged->second);
            }
        }
        return read_data_page(file, page_number);
    } catch (const DatabaseError& error) {
        auto context = error.context();
        context.table_name = table_name;
        context.row_number = row.row_number;
        context.column_number = column.column_number;
        context.column_name = column.name;
        throw DatabaseError(error.code(), error.what(), file.path(), error.page_number(), std::move(context));
    }
}

static std::set<std::uint64_t> long_value_pages_referenced_by_row(const PageFile& file,
                                                           const std::string& table_name,
                                                           const EncodedTableRow& row,
                                                           const ColumnDefinition& column,
                                                           const std::map<std::uint64_t, std::vector<std::uint8_t>>*
                                                               staged_pages = nullptr) {
    if (column.column_number >= row.columns.size() || !row.columns[column.column_number].bytes) {
        return {};
    }
    const auto& definition = *row.columns[column.column_number].bytes;
    if (definition.empty()) {
        return {};
    }
    if (definition.size() < 4) {
        throw_long_value_reference_error(file, table_name, row, column,
                                         "Long-value definition is shorter than its type header");
    }

    const std::uint32_t length_with_flags = read_u32(definition, 0);
    const std::uint32_t value_type = length_with_flags & 0xc0000000u;
    std::uint64_t remaining = length_with_flags & long_value_length_mask;
    if (value_type == long_value_inline_flag) {
        if (definition.size() < 12 || remaining > definition.size() - 12) {
            throw_long_value_reference_error(file, table_name, row, column,
                                             "Inline long-value data is truncated");
        }
        return {};
    }
    if (definition.size() != 12) {
        throw_long_value_reference_error(file, table_name, row, column,
                                         "External long-value definition has an invalid length");
    }

    std::uint16_t row_number = definition[4];
    std::uint64_t page_number = read_u24_le(definition, 5);
    const auto is_available_page = [&](std::uint64_t candidate) {
        return candidate != 0 &&
               (candidate < file.page_count() ||
                (staged_pages != nullptr && staged_pages->count(candidate) != 0));
    };
    if (!is_available_page(page_number)) {
        throw_long_value_reference_error(file, table_name, row, column,
                                         "Long-value pointer references an invalid page", page_number);
    }

    std::set<std::uint64_t> referenced_pages;
    if (value_type == long_value_other_page_flag) {
        const auto page = read_long_value_reference_page(file,
                                                         table_name,
                                                         row,
                                                         column,
                                                         page_number,
                                                         staged_pages);
        if (row_number >= page.rows.size() || page.rows[row_number].deleted) {
            throw_long_value_reference_error(file, table_name, row, column,
                                             "Long-value pointer references an invalid row", page_number);
        }
        if (page.rows[row_number].bytes.size() < remaining) {
            throw_long_value_reference_error(file, table_name, row, column,
                                             "External long-value data is truncated", page_number);
        }
        referenced_pages.insert(page_number);
        return referenced_pages;
    }
    if (value_type != 0) {
        throw_long_value_reference_error(file, table_name, row, column,
                                         "Long-value type flags are unsupported");
    }

    std::set<std::pair<std::uint64_t, std::uint16_t>> visited;
    while (remaining > 0) {
        if (!is_available_page(page_number)) {
            throw_long_value_reference_error(file, table_name, row, column,
                                             "Long-value continuation references an invalid page", page_number);
        }
        if (!visited.emplace(page_number, row_number).second) {
            throw_long_value_reference_error(file, table_name, row, column,
                                             "Long-value continuation contains a cycle", page_number);
        }
        const auto page = read_long_value_reference_page(file,
                                                         table_name,
                                                         row,
                                                         column,
                                                         page_number,
                                                         staged_pages);
        if (row_number >= page.rows.size() || page.rows[row_number].deleted) {
            throw_long_value_reference_error(file, table_name, row, column,
                                             "Long-value continuation references an invalid row", page_number);
        }
        const auto& chunk = page.rows[row_number].bytes;
        if (chunk.size() < long_value_page_pointer_size) {
            throw_long_value_reference_error(file, table_name, row, column,
                                             "Long-value continuation pointer is truncated", page_number);
        }
        const std::size_t chunk_size = std::min<std::uint64_t>(remaining,
                                                               chunk.size() - long_value_page_pointer_size);
        if (chunk_size == 0) {
            throw_long_value_reference_error(file, table_name, row, column,
                                             "Long-value continuation contains no data", page_number);
        }
        referenced_pages.insert(page_number);
        remaining -= chunk_size;
        if (remaining == 0) {
            break;
        }
        row_number = chunk[0];
        page_number = read_u24_le(chunk, 1);
        if (page_number == 0) {
            throw_long_value_reference_error(file, table_name, row, column,
                                             "Long-value continuation ended before its declared length");
        }
    }
    return referenced_pages;
}

void release_unreferenced_long_value_pages(
    const PageFile& file,
    const std::string& table_name,
    const TableDefinition& definition,
    RowId replaced_row_id,
    const EncodedTableRow& replaced_row,
    const std::vector<std::uint8_t>* replacement_row_bytes,
    const std::map<std::uint64_t, std::vector<std::uint8_t>>& staged_long_value_pages,
    std::map<std::uint64_t, std::vector<std::uint8_t>>& updated_pages) {
    std::map<std::uint16_t, std::set<std::uint64_t>> old_pages_by_column;
    std::set<std::uint64_t> referenced_pages;
    for (const auto& column : definition.columns) {
        if (!jet4_is_long_value_type(column.type) || !column.long_value_owned_pages ||
            !column.long_value_free_space_pages) {
            continue;
        }
        auto pages = long_value_pages_referenced_by_row(file, table_name, replaced_row, column);
        if (!pages.empty()) {
            old_pages_by_column.emplace(column.column_number, std::move(pages));
        }
    }
    if (old_pages_by_column.empty()) {
        return;
    }

    if (replacement_row_bytes != nullptr) {
        const auto replacement = decode_row_layout(file,
                                                   table_name,
                                                   replaced_row_id.page_number,
                                                   replaced_row_id.row_number,
                                                   *replacement_row_bytes,
                                                   definition);
        for (const auto& column : definition.columns) {
            if (!jet4_is_long_value_type(column.type)) {
                continue;
            }
            const auto pages = long_value_pages_referenced_by_row(file,
                                                                  table_name,
                                                                  replacement,
                                                                  column,
                                                                  &staged_long_value_pages);
            referenced_pages.insert(pages.begin(), pages.end());
        }
    }

    // A long-value page can hold rows referenced by different table rows, so release it only
    // after checking the remaining live descriptors and the replacement row's allocations.
    TableRowReader reader(file, table_name, definition);
    while (auto row = reader.next()) {
        if (row->page_number == replaced_row_id.page_number && row->row_number == replaced_row_id.row_number) {
            continue;
        }
        for (const auto& column : definition.columns) {
            if (!jet4_is_long_value_type(column.type)) {
                continue;
            }
            const auto pages = long_value_pages_referenced_by_row(file,
                                                                  table_name,
                                                                  *row,
                                                                  column,
                                                                  &staged_long_value_pages);
            referenced_pages.insert(pages.begin(), pages.end());
        }
    }

    std::set<std::uint64_t> released_pages;
    for (const auto& candidate : old_pages_by_column) {
        const auto column = std::find_if(definition.columns.begin(), definition.columns.end(), [&](const auto& item) {
            return item.column_number == candidate.first;
        });
        if (column == definition.columns.end()) {
            throw_table_error(DatabaseErrorCode::corrupted_file,
                              file,
                              table_name,
                              "Long-value usage map references an unknown column");
        }
        std::set<std::uint64_t> unreferenced;
        std::set_difference(candidate.second.begin(), candidate.second.end(),
                            referenced_pages.begin(), referenced_pages.end(),
                            std::inserter(unreferenced, unreferenced.end()));
        if (unreferenced.empty()) {
            continue;
        }

        const auto owned_pages = read_usage_map_pages(file, *column->long_value_owned_pages);
        if (std::any_of(unreferenced.begin(), unreferenced.end(), [&](std::uint64_t page) {
                return !std::binary_search(owned_pages.begin(), owned_pages.end(), page);
            })) {
            throw_table_error(DatabaseErrorCode::corrupted_file,
                              file,
                              table_name,
                              "Long-value reference is missing from its column usage map");
        }
        update_usage_map_row(file, table_name, updated_pages, *column->long_value_owned_pages,
                             {}, unreferenced, false, nullptr);
        update_usage_map_row(file, table_name, updated_pages, *column->long_value_free_space_pages,
                             {}, unreferenced, false, nullptr);
        released_pages.insert(unreferenced.begin(), unreferenced.end());
    }

    if (!released_pages.empty()) {
        mark_global_pages_free(file, updated_pages,
                               std::vector<std::uint64_t>(released_pages.begin(), released_pages.end()));
    }
}

void update_long_value_usage_maps(const PageFile& file,
                                  const std::string& table_name,
                                  const TableDefinition& definition,
                                  const std::map<std::uint16_t, std::set<std::uint64_t>>& pages_by_column,
                                  const std::map<std::uint16_t, std::set<std::uint64_t>>& full_pages_by_column,
                                  std::map<std::uint64_t, std::vector<std::uint8_t>>& updated_pages,
                                  UsageBitmapAllocation& allocation) {
    for (const auto& entry : pages_by_column) {
        const auto column = std::find_if(definition.columns.begin(), definition.columns.end(), [&](const auto& candidate) {
            return candidate.column_number == entry.first;
        });
        if (column == definition.columns.end() || !jet4_is_long_value_type(column->type)) {
            throw_table_error(DatabaseErrorCode::corrupted_file,
                              file,
                              table_name,
                              "Long-value allocation references a non-long-value column");
        }
        if (!column->long_value_owned_pages || !column->long_value_free_space_pages ||
            column->long_value_owned_pages->page_number == 0 ||
            column->long_value_free_space_pages->page_number == 0) {
            DatabaseErrorContext context;
            context.table_name = table_name;
            context.column_number = column->column_number;
            context.column_name = column->name;
            throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                                "Long-value column is missing its Jet4 usage-map references",
                                file.path(),
                                std::nullopt,
                                std::move(context));
        }
        update_usage_map_row(file,
                             table_name,
                             updated_pages,
                             *column->long_value_owned_pages,
                             entry.second,
                             {},
                             false,
                             &allocation);
        // Reused pages stay owned, but a page that no longer holds free space leaves the
        // column free-space map so later inserts do not pick it again.
        const auto full_entry = full_pages_by_column.find(entry.first);
        const std::set<std::uint64_t> no_pages;
        const std::set<std::uint64_t>& full_pages =
            full_entry == full_pages_by_column.end() ? no_pages : full_entry->second;
        std::set<std::uint64_t> free_pages;
        std::set_difference(entry.second.begin(),
                            entry.second.end(),
                            full_pages.begin(),
                            full_pages.end(),
                            std::inserter(free_pages, free_pages.end()));
        update_usage_map_row(file,
                             table_name,
                             updated_pages,
                             *column->long_value_free_space_pages,
                             free_pages,
                             full_pages,
                             false,
                             &allocation);
    }
}

}  // namespace rea_jackcess::detail

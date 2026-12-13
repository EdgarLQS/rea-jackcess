#include "page/page_types.hpp"
#include "catalog/table_definition.hpp"
#include "catalog/usage_map.hpp"
#include "page/data_page.hpp"
#include "page/page_writer.hpp"
#include "util/little_endian.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/row/data_pages.hpp"
#include "write/row/errors.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace rea_jackcess::detail {

std::uint32_t read_u24_le(const std::vector<std::uint8_t>& bytes, std::uint64_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 16);
}

void write_u24_le(std::vector<std::uint8_t>& bytes, std::uint64_t offset, std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xff);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xff);
    bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xff);
}

bool row_fits_on_data_page(const PageFile& file,
                           const std::string& table_name,
                           const std::vector<std::uint8_t>& page,
                           std::uint64_t row_size) {
    const std::uint16_t row_count = read_u16(page, data_page_row_count_offset);
    const std::uint16_t free_space = read_u16(page, 2);
    if (row_count > 255 || free_space > page.size() - data_page_row_directory_offset) {
        throw_table_error(DatabaseErrorCode::corrupted_file,
                          file,
                          table_name,
                          "Data page row count or free space is invalid");
    }
    if (row_count == 255 || row_size + 2 > free_space) {
        return false;
    }

    const std::uint64_t directory_end =
        data_page_row_directory_offset + static_cast<std::uint64_t>(row_count + 1) * 2;
    const std::uint16_t previous_start = row_count == 0
                                             ? static_cast<std::uint16_t>(page.size())
                                             : static_cast<std::uint16_t>(
                                                   read_u16(page,
                                                            data_page_row_directory_offset +
                                                                static_cast<std::uint64_t>(row_count - 1) * 2) &
                                                   data_page_row_offset_mask);
    return row_size <= previous_start && previous_start - row_size >= directory_end;
}

DataPage validate_data_page(const PageFile& file,
                            const std::string& table_name,
                            std::uint64_t page_number,
                            std::uint64_t definition_page_number,
                            const std::vector<std::uint8_t>& page) {
    DataPage parsed = parse_data_page(file, page_number, page);
    if (read_u32(page, data_page_table_definition_offset) != definition_page_number) {
        throw_table_error(DatabaseErrorCode::corrupted_file,
                          file,
                          table_name,
                          "Data page references a different table definition",
                          page_number);
    }
    return parsed;
}

std::vector<std::uint8_t> new_data_page(std::uint32_t page_size,
                                        std::uint64_t definition_page_number) {
    std::vector<std::uint8_t> page(page_size, 0);
    page[0] = static_cast<std::uint8_t>(PageType::data);
    page[1] = 0x01;
    write_u16(page, 2, static_cast<std::uint16_t>(page_size - data_page_row_directory_offset));
    write_u32(page, data_page_table_definition_offset, static_cast<std::uint32_t>(definition_page_number));
    write_u16(page, data_page_row_count_offset, 0);
    return page;
}

std::uint16_t append_row_to_page(std::vector<std::uint8_t>& page,
                                const std::vector<std::uint8_t>& row,
                                std::uint16_t row_flags) {
    const std::uint16_t row_count = read_u16(page, data_page_row_count_offset);
    const std::uint16_t previous_start = row_count == 0
                                             ? static_cast<std::uint16_t>(page.size())
                                             : static_cast<std::uint16_t>(
                                                   read_u16(page,
                                                            data_page_row_directory_offset +
                                                                static_cast<std::uint64_t>(row_count - 1) * 2) &
                                                   data_page_row_offset_mask);
    const std::uint16_t start = static_cast<std::uint16_t>(previous_start - row.size());
    std::copy(row.begin(), row.end(), page.begin() + start);
    write_u16(page,
              data_page_row_directory_offset + static_cast<std::uint64_t>(row_count) * 2,
              static_cast<std::uint16_t>(start | row_flags));
    write_u16(page, data_page_row_count_offset, static_cast<std::uint16_t>(row_count + 1));
    const std::uint16_t free_space = read_u16(page, 2);
    write_u16(page, 2, static_cast<std::uint16_t>(free_space - row.size() - 2));
    return row_count;
}

std::vector<std::uint8_t> compact_data_page_with_row_replacement(
    const PageFile& file,
    const std::string& table_name,
    const std::vector<std::uint8_t>& page,
    const DataPage& data_page,
    std::uint16_t row_number,
    const std::vector<std::uint8_t>& replacement_row) {
    if (row_number >= data_page.rows.size()) {
        throw_table_error(DatabaseErrorCode::corrupted_file,
                          file,
                          table_name,
                          "Data-page row to compact is outside its row directory",
                          data_page.page_number);
    }

    const std::uint64_t directory_end =
        data_page_row_directory_offset + static_cast<std::uint64_t>(data_page.rows.size()) * 2;
    if (directory_end > page.size()) {
        throw_table_error(DatabaseErrorCode::corrupted_file,
                          file,
                          table_name,
                          "Data-page row directory exceeds the page while compacting",
                          data_page.page_number);
    }

    std::vector<std::uint8_t> compacted_page = page;
    std::fill(compacted_page.begin() + static_cast<std::ptrdiff_t>(directory_end), compacted_page.end(), 0);

    std::uint16_t next_start = static_cast<std::uint16_t>(compacted_page.size());
    for (std::uint16_t index = 0; index < data_page.rows.size(); ++index) {
        const auto& row = data_page.rows[index];
        const auto& row_bytes = index == row_number ? replacement_row : row.bytes;
        if (next_start < directory_end || row_bytes.size() > next_start - directory_end) {
            throw_table_error(DatabaseErrorCode::corrupted_file,
                              file,
                              table_name,
                              "Compacted data-page rows exceed the available row region",
                              data_page.page_number);
        }

        const auto start = static_cast<std::uint16_t>(next_start - row_bytes.size());
        std::copy(row_bytes.begin(),
                  row_bytes.end(),
                  compacted_page.begin() + static_cast<std::ptrdiff_t>(start));

        const std::uint64_t row_location_offset =
            data_page_row_directory_offset + static_cast<std::uint64_t>(index) * 2;
        const std::uint16_t old_location = read_u16(page, row_location_offset);
        const std::uint16_t row_flags = static_cast<std::uint16_t>(old_location & ~data_page_row_offset_mask);
        write_u16(compacted_page, row_location_offset, static_cast<std::uint16_t>(start | row_flags));
        next_start = start;
    }

    write_u16(compacted_page, 2, static_cast<std::uint16_t>(next_start - directory_end));
    (void)validate_data_page(file,
                             table_name,
                             data_page.page_number,
                             read_u32(page, data_page_table_definition_offset),
                             compacted_page);
    return compacted_page;
}

std::vector<std::uint8_t>& mutable_page(std::map<std::uint64_t, std::vector<std::uint8_t>>& pages,
                                        const PageFile& file,
                                        std::uint64_t page_number) {
    const auto existing = pages.find(page_number);
    if (existing != pages.end()) {
        return existing->second;
    }
    return pages.emplace(page_number, file.read_page(page_number)).first->second;
}

// Appends `count` empty usage-map rows (69 bytes each, inline map with no owned pages) to the
// table's selector usage-map page, growing the row directory and shrinking the free-space header.
// On success returns true and fills `row_numbers` with the zero-based new row numbers; returns
// false when the page has no room.
bool append_empty_usage_map_rows(const PageFile& file,
                                 const std::string& table_name,
                                 std::map<std::uint64_t, std::vector<std::uint8_t>>& staged_pages,
                                 std::uint64_t page_number,
                                 std::uint8_t count,
                                 std::vector<std::uint8_t>& row_numbers) {
    constexpr std::uint64_t usage_map_row_size = 69;
    constexpr std::uint64_t row_directory_offset = 14;
    auto& page = mutable_page(staged_pages, file, page_number);
    if (page.size() != file.format().page_size ||
        page[0] != static_cast<std::uint8_t>(PageType::data)) {
        throw_table_error(DatabaseErrorCode::corrupted_file, file, table_name,
                          "Usage-map selector page is not a data page", page_number);
    }
    const std::uint16_t row_count = read_u16(page, 12);
    const std::uint64_t new_count = static_cast<std::uint64_t>(row_count) + count;
    const std::uint16_t last_row_start =
        row_count == 0 ? static_cast<std::uint16_t>(page.size())
                       : static_cast<std::uint16_t>(read_u16(page, row_directory_offset +
                                                                     static_cast<std::uint64_t>(row_count - 1) * 2) &
                                                    0x1fff);
    const std::uint64_t directory_end = row_directory_offset + (new_count + 1) * 2;
    if (new_count > 255 || last_row_start < count * usage_map_row_size ||
        last_row_start - count * usage_map_row_size < directory_end) {
        return false;
    }
    for (std::uint8_t i = 0; i < count; ++i) {
        const auto row_number = static_cast<std::uint16_t>(row_count + i);
        const auto start = static_cast<std::uint16_t>(last_row_start - (i + 1) * usage_map_row_size);
        write_u16(page, row_directory_offset + static_cast<std::uint64_t>(row_number) * 2, start);
        std::fill(page.begin() + static_cast<std::ptrdiff_t>(start),
                  page.begin() + static_cast<std::ptrdiff_t>(start + usage_map_row_size), 0);
    }
    write_u16(page, 12, static_cast<std::uint16_t>(new_count));
    const auto old_free = read_u16(page, 2);
    const auto consumed = static_cast<std::uint64_t>(count) * (usage_map_row_size + 2);
    write_u16(page, 2, static_cast<std::uint16_t>(old_free >= consumed ? old_free - consumed : 0));
    row_numbers.clear();
    for (std::uint8_t i = 0; i < count; ++i) {
        row_numbers.push_back(static_cast<std::uint8_t>(row_count + i));
    }
    return true;
}

void update_usage_map_row(const PageFile& file,
                          const std::string& table_name,
                          std::map<std::uint64_t, std::vector<std::uint8_t>>& staged_pages,
                          const UsageMapReference& reference,
                          const std::set<std::uint64_t>& add_pages,
                          const std::set<std::uint64_t>& remove_pages,
                          bool convert_empty_reference_map,
                          UsageBitmapAllocation* allocation) {
    if (add_pages.empty() && remove_pages.empty()) {
        return;
    }
    auto& usage_page = mutable_page(staged_pages, file, reference.page_number);
    const DataPage parsed = parse_data_page(file, reference.page_number, usage_page);
    if (reference.row_number >= parsed.rows.size()) {
        throw_table_error(DatabaseErrorCode::corrupted_file,
                          file,
                          table_name,
                          "Table usage map references a missing declaration row",
                          reference.page_number);
    }
    const auto& declaration = parsed.rows[reference.row_number];
    if (declaration.deleted || declaration.overflow || declaration.bytes.size() < 5) {
        throw_table_error(DatabaseErrorCode::corrupted_file,
                          file,
                          table_name,
                          "Table usage map declaration is invalid",
                          reference.page_number);
    }

    std::vector<std::uint8_t> bytes = declaration.bytes;
    constexpr std::size_t bitmap_offset = 4;
    const auto pages_per_bitmap = (file.format().page_size - bitmap_offset) * 8;
    const auto slots = (bytes.size() - 1) / 4;
    const auto change_reference_bit = [&](std::uint64_t page_number, bool add) {
        const auto slot = page_number / pages_per_bitmap;
        if (slot >= slots) {
            if (add) {
                unsupported_table_write(file, table_name, "Usage map has no reference slot for this page");
            }
            return;
        }
        const auto pointer = 1 + slot * 4;
        auto bitmap_page = read_u32(bytes, pointer);
        if (bitmap_page == 0) {
            if (!add) {
                return;
            }
            if (allocation == nullptr ||
                allocation->first_page + allocation->pages.size() >= 0x1000000) {
                unsupported_table_write(file, table_name, "Cannot allocate a usage map bitmap page");
            }
            bitmap_page = static_cast<std::uint32_t>(allocation->first_page + allocation->pages.size());
            auto& bitmap = staged_pages.emplace(bitmap_page,
                                                std::vector<std::uint8_t>(file.format().page_size, 0))
                               .first->second;
            bitmap[0] = static_cast<std::uint8_t>(PageType::usage_map);
            bitmap[1] = 1;
            allocation->pages.push_back(bitmap_page);
            write_u32(bytes, pointer, bitmap_page);
        }
        if (bitmap_page >= file.page_count() &&
            (allocation == nullptr ||
             std::find(allocation->pages.begin(), allocation->pages.end(), bitmap_page) == allocation->pages.end())) {
            throw_table_error(DatabaseErrorCode::corrupted_file, file, table_name,
                              "Usage map references a bitmap outside the database", bitmap_page);
        }
        auto& bitmap = mutable_page(staged_pages, file, bitmap_page);
        if (bitmap[0] != static_cast<std::uint8_t>(PageType::usage_map)) {
            throw_table_error(DatabaseErrorCode::corrupted_file, file, table_name,
                              "Usage map bitmap has an invalid page type", bitmap_page);
        }
        const auto bit = page_number % pages_per_bitmap;
        auto& byte = bitmap[bitmap_offset + bit / 8];
        const auto mask = static_cast<std::uint8_t>(1u << (bit % 8));
        byte = static_cast<std::uint8_t>(add ? byte | mask : byte & ~mask);
    };
    const auto write_declaration = [&] {
        std::copy(bytes.begin(), bytes.end(), usage_page.begin() + declaration.start_offset);
    };
    if (bytes[0] == 1) {
        const auto has_bitmap_page = std::any_of(
            bytes.begin() + 1, bytes.end(), [](std::uint8_t value) { return value != 0; });
        if (has_bitmap_page || !convert_empty_reference_map) {
            for (const auto page : remove_pages) {
                change_reference_bit(page, false);
            }
            for (const auto page : add_pages) {
                change_reference_bit(page, true);
            }
            write_declaration();
            return;
        }
        std::fill(bytes.begin(), bytes.end(), 0);
    } else if (bytes[0] != 0) {
        unsupported_table_write(file, table_name, "Unsupported table usage map type for row insertion");
    }

    const std::uint64_t bitmap_size = bytes.size() - 5;
    std::uint64_t first_page = read_u32(bytes, 1);
    std::set<std::uint64_t> pages;
    for (std::uint64_t byte_index = 0; byte_index < bitmap_size; ++byte_index) {
        for (std::uint8_t bit = 0; bit < 8; ++bit) {
            if ((bytes[5 + byte_index] & static_cast<std::uint8_t>(1u << bit)) != 0) {
                pages.insert(first_page + byte_index * 8 + bit);
            }
        }
    }
    for (const std::uint64_t page_number : remove_pages) {
        pages.erase(page_number);
    }
    pages.insert(add_pages.begin(), add_pages.end());

    if (!pages.empty()) {
        const std::uint64_t new_first_page = (*pages.begin() / 8) * 8;
        const std::uint64_t last_page = *pages.rbegin();
        if (last_page - new_first_page >= bitmap_size * 8) {
            std::fill(bytes.begin(), bytes.end(), 0);
            bytes[0] = 1;
            for (const auto number : pages) {
                change_reference_bit(number, true);
            }
            write_declaration();
            return;
        }
        first_page = new_first_page;
    }
    write_u32(bytes, 1, static_cast<std::uint32_t>(first_page));
    std::fill(bytes.begin() + 5, bytes.end(), 0);
    for (const std::uint64_t page_number : pages) {
        const std::uint64_t bit_index = page_number - first_page;
        bytes[5 + bit_index / 8] |= static_cast<std::uint8_t>(1u << (bit_index % 8));
    }
    write_declaration();
}

PhysicalRowLocation locate_final_row(const PageFile& file,
                                     const ReadableTableSchema& table,
                                     const TableDefinition& definition,
                                     const std::set<std::uint64_t>& owned_pages,
                                     RowId row_id) {
    std::uint64_t page_number = row_id.page_number;
    std::uint16_t row_number = row_id.row_number;
    bool header_row = true;
    std::set<std::pair<std::uint64_t, std::uint16_t>> visited;

    while (true) {
        const RowId current_row_id{page_number, row_number};
        if (!visited.emplace(page_number, row_number).second) {
            throw_row_error(DatabaseErrorCode::corrupted_file,
                            file,
                            table.name,
                            current_row_id,
                            "Row overflow chain contains a cycle");
        }
        if (page_number == 0 || page_number >= file.page_count() ||
            owned_pages.find(page_number) == owned_pages.end()) {
            throw_row_error(DatabaseErrorCode::corrupted_file,
                            file,
                            table.name,
                            current_row_id,
                            "Row overflow pointer references a page outside the table");
        }

        const auto page = file.read_page(page_number);
        const DataPage data_page = validate_data_page(file,
                                                     table.name,
                                                     page_number,
                                                     table.definition_page_number,
                                                     page);
        if (row_number >= data_page.rows.size()) {
            throw_row_error(DatabaseErrorCode::corrupted_file,
                            file,
                            table.name,
                            current_row_id,
                            "Row overflow pointer references a missing data-page row");
        }
        const DataPageRow row = data_page.rows[row_number];
        if (header_row && row.deleted) {
            throw_row_error(DatabaseErrorCode::unsupported_operation,
                            file,
                            table.name,
                            current_row_id,
                            "RowId refers to a deleted row");
        }
        if (!header_row && !row.deleted) {
            throw_row_error(DatabaseErrorCode::corrupted_file,
                            file,
                            table.name,
                            current_row_id,
                            "Row overflow data is not marked deleted");
        }
        if (row.deleted && row.overflow) {
            throw_row_error(DatabaseErrorCode::corrupted_file,
                            file,
                            table.name,
                            current_row_id,
                            "Row overflow pointer is marked both deleted and overflow");
        }
        if (!row.overflow) {
            return {page_number, row_number, row};
        }
        if (row.bytes.size() < 4) {
            throw_row_error(DatabaseErrorCode::corrupted_file,
                            file,
                            table.name,
                            current_row_id,
                            "Row overflow pointer is truncated");
        }

        row_number = row.bytes[0];
        page_number = read_u24_le(row.bytes, 1);
        header_row = false;
    }
}

}  // namespace rea_jackcess::detail

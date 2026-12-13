#pragma once

#include "write/jet4_row_writer.hpp"
#include "catalog/row_reader.hpp"
#include "page/data_page.hpp"

#include <set>
#include <utility>

namespace rea_jackcess::detail {

inline constexpr std::uint64_t data_page_row_count_offset = 12;
inline constexpr std::uint64_t data_page_row_directory_offset = 14;
inline constexpr std::uint64_t data_page_table_definition_offset = 4;
inline constexpr std::uint16_t data_page_row_offset_mask = 0x1fff;
inline constexpr std::uint16_t data_page_deleted_row_mask = 0x8000;
inline constexpr std::uint16_t data_page_overflow_row_mask = 0x4000;
inline constexpr std::uint32_t long_value_length_mask = 0x3fffffffu;
inline constexpr std::uint32_t long_value_inline_flag = 0x80000000u;
inline constexpr std::uint32_t long_value_other_page_flag = 0x40000000u;
inline constexpr std::uint64_t jet4_v2000_max_long_value_row_size = 2032;
inline constexpr std::uint64_t long_value_page_pointer_size = 4;
// Table-definition column flag marking a LONG AutoNumber column.
inline constexpr std::uint8_t auto_number_column_flag = 0x04;
// Table-definition header offset holding the last AutoNumber value written (Jet4 V2000/V2003).
inline constexpr std::uint64_t next_auto_number_offset = 20;
// ACE stores the shared complex-type AutoNumber counter at this table-definition header offset.
inline constexpr std::uint64_t next_complex_number_offset = 28;

struct PendingLongValue {
    std::uint16_t column_number; // Column ordinal in the table definition.
    std::size_t definition_offset; // Byte offset of the long-value reference in the row.
    std::vector<std::uint8_t> bytes; // Long-value payload.
};

struct EncodedRow {
    std::vector<std::uint8_t> bytes; // Encoded row storage.
    std::vector<PendingLongValue> pending_long_values; // References still to be patched.
};

struct LongValuePageSet {
    std::map<std::uint64_t, std::vector<std::uint8_t>> pages; // Page bytes by page number.
    // Pages allocated by this operation; the rest were reused from the free-space map.
    std::set<std::uint64_t> appended_pages;
    std::map<std::uint16_t, std::set<std::uint64_t>> pages_by_column; // Owned page numbers by column ordinal.
    // Pages that still belong to the column but no longer have room for another value.
    std::map<std::uint16_t, std::set<std::uint64_t>> full_pages_by_column;
    std::uint64_t next_page_number; // Next available page number.
};

struct UsageBitmapAllocation {
    std::uint64_t first_page; // First bitmap page number.
    std::vector<std::uint64_t> pages; // Allocated bitmap page numbers.
};

struct Jet4IndexPageUpdates {
    std::map<std::uint64_t, std::vector<std::uint8_t>> pages; // Staged index bytes by page number.
    std::map<std::size_t, std::int64_t> count_deltas; // Distinct-key count changes by physical index.
};

inline constexpr std::uint8_t index_unique_flag = 0x01;
inline constexpr std::uint8_t index_ignore_nulls_flag = 0x02;
inline constexpr std::uint8_t index_required_flag = 0x08;
inline constexpr std::uint8_t primary_index_type = 1;

struct EncodedIndexKey {
    std::vector<std::uint8_t> bytes; // Truncated key bytes.
    std::size_t null_count = 0; // Number of null key components.
};

// Old row values of the row a write is about, kept so the parent side of a relationship can
// still locate dependent rows after the row itself has been rewritten.
struct CascadeSeed {
    bool captured = false; // Whether old values were captured.
    std::vector<Value> values; // Pre-write values in column order.

    void capture(std::vector<Value> decoded) {
        values = std::move(decoded);
        captured = true;
    }
};

struct PhysicalRowLocation {
    std::uint64_t page_number; // Resolved physical page number.
    std::uint16_t row_number; // Zero-based slot on the physical page.
    DataPageRow row; // Resolved row descriptor.
};

}  // namespace rea_jackcess::detail

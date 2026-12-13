#pragma once

#include "write/row/write_types.hpp"

namespace rea_jackcess::detail {

/// Reads a little-endian 24-bit integer at a caller-checked byte offset.
std::uint32_t read_u24_le(const std::vector<std::uint8_t>& bytes, std::uint64_t offset);

/// Stores the low 24 bits of value at a caller-checked byte offset.
void write_u24_le(std::vector<std::uint8_t>& bytes, std::uint64_t offset, std::uint32_t value);

/// Checks whether row_size bytes and a new directory entry fit on the page.
bool row_fits_on_data_page(const PageFile& file,
                           const std::string& table_name,
                           const std::vector<std::uint8_t>& page,
                           std::uint64_t row_size);

/// Parses the page and verifies its owner against definition_page_number.
DataPage validate_data_page(const PageFile& file,
                            const std::string& table_name,
                            std::uint64_t page_number,
                            std::uint64_t definition_page_number,
                            const std::vector<std::uint8_t>& page);

/// Returns a page_size-byte data page initialized for the given table definition.
std::vector<std::uint8_t> new_data_page(std::uint32_t page_size,
                                        std::uint64_t definition_page_number);

/// Appends encoded bytes and returns the zero-based slot. Caller checks capacity first.
std::uint16_t append_row_to_page(std::vector<std::uint8_t>& page,
                                const std::vector<std::uint8_t>& row,
                                std::uint16_t row_flags = 0);

/// Rebuilds page bytes with the given slot replaced, preserving directory positions.
std::vector<std::uint8_t> compact_data_page_with_row_replacement(
    const PageFile& file,
    const std::string& table_name,
    const std::vector<std::uint8_t>& page,
    const DataPage& data_page,
    std::uint16_t row_number,
    const std::vector<std::uint8_t>& replacement_row);

/// Returns a staged page by number, loading the file bytes on first access.
std::vector<std::uint8_t>& mutable_page(std::map<std::uint64_t, std::vector<std::uint8_t>>& pages,
                                        const PageFile& file,
                                        std::uint64_t page_number);

/// Appends count inline maps and returns their slots in row_numbers. Returns false if full.
bool append_empty_usage_map_rows(const PageFile& file,
                                 const std::string& table_name,
                                 std::map<std::uint64_t, std::vector<std::uint8_t>>& staged_pages,
                                 std::uint64_t page_number,
                                 std::uint8_t count,
                                 std::vector<std::uint8_t>& row_numbers);

/// Stages page membership changes at reference. allocation supplies additional bitmap pages.
void update_usage_map_row(const PageFile& file,
                          const std::string& table_name,
                          std::map<std::uint64_t, std::vector<std::uint8_t>>& staged_pages,
                          const UsageMapReference& reference,
                          const std::set<std::uint64_t>& add_pages,
                          const std::set<std::uint64_t>& remove_pages,
                          bool convert_empty_reference_map,
                          UsageBitmapAllocation* allocation = nullptr);

/// Follows overflow references from row_id and returns the physical page and slot.
/// Throws DatabaseError for corrupt references or unsupported row layouts.
PhysicalRowLocation locate_final_row(const PageFile& file,
                                     const ReadableTableSchema& table,
                                     const TableDefinition& definition,
                                     const std::set<std::uint64_t>& owned_pages,
                                     RowId row_id);

}  // namespace rea_jackcess::detail

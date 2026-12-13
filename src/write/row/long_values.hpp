#pragma once

#include "write/row/write_types.hpp"

namespace rea_jackcess::detail {

/// Stages long values, patching row references. first_page_number starts the range of new pages.
LongValuePageSet allocate_long_value_pages(const PageFile& file,
                                           const std::string& table_name,
                                           const TableDefinition& definition,
                                           EncodedRow& row,
                                           std::uint64_t first_page_number);

/// Stages long values, patching row references. first_page_number starts the range of new pages.
LongValuePageSet allocate_long_value_pages(const PageFile& file,
                                           const std::string& table_name,
                                           const TableDefinition& definition,
                                           std::vector<EncodedRow>& rows,
                                           std::uint64_t first_page_number);

/// Stages reclamation of pages no longer referenced after replacing or deleting a row.
/// A null replacement_row_bytes denotes deletion. Shared pages remain allocated.
void release_unreferenced_long_value_pages(
    const PageFile& file,
    const std::string& table_name,
    const TableDefinition& definition,
    RowId replaced_row_id,
    const EncodedTableRow& replaced_row,
    const std::vector<std::uint8_t>* replacement_row_bytes,
    const std::map<std::uint64_t, std::vector<std::uint8_t>>& staged_long_value_pages,
    std::map<std::uint64_t, std::vector<std::uint8_t>>& updated_pages);

/// Updates column ownership and free space in updated_pages, using allocation for bitmaps.
void update_long_value_usage_maps(const PageFile& file,
                                  const std::string& table_name,
                                  const TableDefinition& definition,
                                  const std::map<std::uint16_t, std::set<std::uint64_t>>& pages_by_column,
                                  const std::map<std::uint16_t, std::set<std::uint64_t>>& full_pages_by_column,
                                  std::map<std::uint64_t, std::vector<std::uint8_t>>& updated_pages,
                                  UsageBitmapAllocation& allocation);

}  // namespace rea_jackcess::detail

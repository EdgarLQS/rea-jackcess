#pragma once

#include "write/row/write_types.hpp"

namespace rea_jackcess::detail {

/// Returns whether a logical primary key refers to the physical index number.
bool is_primary_index(const TableDefinition& definition, std::size_t physical_index);

/// Checks null policy for a candidate key and rejects missing required values.
bool includes_new_index_key(const PageFile& file, const std::string& table_name,
                           const PhysicalIndexDefinition& index, bool primary,
                           const EncodedIndexKey& key);

/// Stages removal of the old key and optional replacement for the same logical row_id.
/// A null new_values denotes deletion.
void maintain_index_key_change(const PageFile& file,
                               const ReadableTableSchema& table,
                               const TableDefinition& definition,
                               Jet4IndexPageUpdates& updates,
                               const EncodedTableRow& old_row,
                               RowId row_id,
                               const std::vector<Value>* new_values);

/// Applies staged distinct-key count changes to table definition bytes in pages.
void apply_index_count_deltas(const PageFile& file,
                              const std::string& table_name,
                              std::uint64_t definition_page_number,
                              const TableDefinition& definition,
                              const Jet4IndexPageUpdates& updates,
                              std::map<std::uint64_t, std::vector<std::uint8_t>>& pages);

}  // namespace rea_jackcess::detail

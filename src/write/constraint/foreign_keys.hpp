#pragma once

#include "write/row/write_types.hpp"

namespace rea_jackcess::detail {

/// Returns decoded values in definition order for the encoded source row.
std::vector<Value> decode_row_values(const PageFile& file, const ReadableTableSchema& table,
                                     const TableDefinition& definition, const EncodedTableRow& row);

/// Checks relationships against schema. old_row is null on insert, new_values on delete.
void validate_foreign_keys(const PageFile& file, const TableSchemaCatalog& schema,
                           const ReadableTableSchema& table, const TableDefinition& definition,
                           const EncodedTableRow* old_row, const std::vector<Value>* new_values);

/// Applies dependent edits using the old parent keys. A null new_values means deletion.
void cascade_parent_dependents(Jet4WriteContext& context,
                               std::size_t table_index,
                               const std::vector<Value>& old_values,
                               const std::vector<Value>* new_values);

}  // namespace rea_jackcess::detail

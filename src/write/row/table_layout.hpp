#pragma once

#include "write/row/write_types.hpp"

namespace rea_jackcess::detail {

/// Reloads the definition and restores cached properties. Rejects inconsistent metadata.
TableDefinition read_current_table_definition(const PageFile& file,
                                              const ReadableTableSchema& table);

/// Checks the target layout. Each allow flag opts into a specialized write path.
/// Throws DatabaseError on unsupported targets or malformed metadata.
void validate_local_table(const PageFile& file,
                          const ReadableTableSchema& table,
                          const TableDefinition& definition,
                          bool allow_catalog_table = false,
                          bool allow_flat_table = false,
                          bool allow_complex = false);

}  // namespace rea_jackcess::detail

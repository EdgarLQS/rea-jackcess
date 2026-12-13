#pragma once

#include "write/row/write_types.hpp"

namespace rea_jackcess::detail {

/// Throws DatabaseError with the supplied code, table name and optional page number.
[[noreturn]] void throw_table_error(DatabaseErrorCode code,
                                   const PageFile& file,
                                   const std::string& table_name,
                                   const char* message,
                                   std::optional<std::uint64_t> page_number = std::nullopt);

/// Rethrows a DatabaseError, filling only missing table and row context.
[[noreturn]] void rethrow_with_table_context(const PageFile& file,
                                             const std::string& table_name,
                                             const DatabaseError& error,
                                             std::optional<std::uint64_t> row_number = std::nullopt);

/// Throws DatabaseError for the logical page and slot identified by row_id.
[[noreturn]] void throw_row_error(DatabaseErrorCode code,
                                  const PageFile& file,
                                  const std::string& table_name,
                                  RowId row_id,
                                  const char* message);

/// Reports an unsupported table operation with its source path and table name.
[[noreturn]] void unsupported_table_write(const PageFile& file,
                                          const std::string& table_name,
                                          const char* message);

/// Throws unsupported_operation with the column name, ordinal and definition page.
[[noreturn]] void unsupported_column_write(const PageFile& file,
                                           const ReadableTableSchema& table,
                                           const ColumnDefinition& column,
                                           const char* message);

/// Reports a value that cannot be represented by the target column.
[[noreturn]] void invalid_column_value(const PageFile& file,
                                       const ReadableTableSchema& table,
                                       const ColumnDefinition& column,
                                       const char* message);

}  // namespace rea_jackcess::detail

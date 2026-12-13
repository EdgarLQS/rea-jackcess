#include "catalog/table_definition.hpp"
#include "page/page_writer.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/row/errors.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace rea_jackcess::detail {

[[noreturn]] void throw_table_error(DatabaseErrorCode code,
                                   const PageFile& file,
                                   const std::string& table_name,
                                   const char* message,
                                   std::optional<std::uint64_t> page_number) {
    DatabaseErrorContext context;
    context.table_name = table_name;
    throw DatabaseError(code, message, file.path(), page_number, std::move(context));
}

[[noreturn]] void rethrow_with_table_context(const PageFile& file,
                                             const std::string& table_name,
                                             const DatabaseError& error,
                                             std::optional<std::uint64_t> row_number) {
    auto context = error.context();
    if (!context.table_name) {
        context.table_name = table_name;
    }
    if (row_number && !context.row_number) {
        context.row_number = row_number;
    }
    throw DatabaseError(error.code(), error.what(), file.path(), error.page_number(), std::move(context));
}

[[noreturn]] void throw_row_error(DatabaseErrorCode code,
                                  const PageFile& file,
                                  const std::string& table_name,
                                  RowId row_id,
                                  const char* message) {
    DatabaseErrorContext context;
    context.table_name = table_name;
    context.row_number = row_id.row_number;
    throw DatabaseError(code, message, file.path(), row_id.page_number, std::move(context));
}

[[noreturn]] void unsupported_table_write(const PageFile& file,
                                          const std::string& table_name,
                                          const char* message) {
    throw_table_error(DatabaseErrorCode::unsupported_operation, file, table_name, message);
}

[[noreturn]] void unsupported_column_write(const PageFile& file,
                                           const ReadableTableSchema& table,
                                           const ColumnDefinition& column,
                                           const char* message) {
    DatabaseErrorContext context;
    context.table_name = table.name;
    context.column_number = column.column_number;
    context.column_name = column.name;
    throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                        message,
                        file.path(),
                        table.definition_page_number,
                        std::move(context));
}

[[noreturn]] void invalid_column_value(const PageFile& file,
                                       const ReadableTableSchema& table,
                                       const ColumnDefinition& column,
                                       const char* message) {
    unsupported_column_write(file, table, column, message);
}

}  // namespace rea_jackcess::detail

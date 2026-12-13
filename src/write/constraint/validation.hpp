#pragma once

#include "write/row/write_types.hpp"

namespace rea_jackcess::detail {

/// Evaluates the column expression against row and returns the stored cell bytes.
std::vector<std::uint8_t> encode_calculated_cell(const PageFile& file,
                                                 const ReadableTableSchema& table,
                                                 const ColumnDefinition& column,
                                                 const std::vector<Value>& row);

/// Evaluates the default expression for the target column in the given table.
Value evaluate_column_default(const PageFile& file, const ReadableTableSchema& table,
                              const ColumnDefinition& column);

/// Returns whether the table at table_index has any active column validators.
bool has_column_validators(const Jet4WriteContext& context, std::size_t table_index);

/// Applies caller validators in place to values and propagates callback errors.
void apply_column_validators(const Jet4WriteContext& context,
                             std::size_t table_index,
                             std::vector<Value>& values);

/// Compares two byte strings ignoring ASCII letter case only.
bool ascii_equal_ignore_case(std::string_view left, std::string_view right);

/// Checks candidate row values against column rules. Violations raise DatabaseError.
void validate_column_rules(const PageFile& file, const ReadableTableSchema& table,
                           const TableDefinition& definition, const std::vector<Value>& row);

/// Evaluates the table rule against row. Violations raise constraint_violation.
void validate_table_rule(const PageFile& file, const ReadableTableSchema& table,
                         const TableDefinition& definition, const std::vector<Value>& row);

}  // namespace rea_jackcess::detail

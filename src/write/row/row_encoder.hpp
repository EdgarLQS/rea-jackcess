#pragma once

#include "write/row/write_types.hpp"

namespace rea_jackcess::detail {

/// Returns the fixed section size in bytes. Throws DatabaseError for an unsupported layout.
std::uint64_t fixed_row_data_size(const PageFile& file,
                                  const ReadableTableSchema& table,
                                  const TableDefinition& definition,
                                  bool preserve_raw = false);

/// Converts ISO local date-time text to an Access serial, rejecting invalid values.
double encode_date_serial(const PageFile& file,
                          const ReadableTableSchema& table,
                          const ColumnDefinition& column,
                          std::string_view text);

/// Encodes UTF-8 input for storage. Exceeding maximum_code_units reports size_error.
std::vector<std::uint8_t> encode_utf8_text(const PageFile& file,
                                           const ReadableTableSchema& table,
                                           const ColumnDefinition& column,
                                           const std::string& value,
                                           std::uint64_t maximum_code_units,
                                           const char* size_error);

/// Encodes UTF-8 MEMO text using the long-value size limit.
std::vector<std::uint8_t> encode_memo_text(const PageFile& file,
                                          const ReadableTableSchema& table,
                                          const ColumnDefinition& column,
                                          const std::string& value);

/// Builds row bytes and pending long values. An original row permits preserving raw fields.
/// Throws std::invalid_argument on insert width mismatch or DatabaseError for unsupported values.
EncodedRow encode_row(const PageFile& file,
                      const ReadableTableSchema& table,
                      const TableDefinition& definition,
                      const std::vector<Value>& values,
                      std::uint64_t fixed_data_size,
                      const EncodedTableRow* original = nullptr,
                      const std::vector<std::uint8_t>* property_bytes = nullptr,
                      bool catalog_object = false);

}  // namespace rea_jackcess::detail

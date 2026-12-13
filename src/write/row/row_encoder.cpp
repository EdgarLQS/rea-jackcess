#include "catalog/row_reader.hpp"
#include "catalog/table_definition.hpp"
#include "page/page_writer.hpp"
#include "util/little_endian.hpp"
#include "value/jet4_value.hpp"
#include "value/text_codec.hpp"
#include "write/jet4_fixed_type.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/jet4_variable_type.hpp"
#include "write/row/errors.hpp"
#include "write/row/row_encoder.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace rea_jackcess::detail {

std::uint64_t fixed_row_data_size(const PageFile& file,
                                  const ReadableTableSchema& table,
                                  const TableDefinition& definition,
                                  bool preserve_raw) {
    // The header's maximum column count may exceed the number of defined columns (Access leaves it
    // optimistic after a delete); the defined columns themselves must still be contiguous.
    if (definition.maximum_column_count == 0 ||
        definition.maximum_column_count < definition.columns.size()) {
        unsupported_table_write(file,
                                table.name,
                                "Row writing requires a header column count covering every column");
    }
    std::uint64_t data_size = 0;
    std::vector<const ColumnDefinition*> variable_columns(definition.variable_column_count, nullptr);
    for (std::size_t index = 0; index < definition.columns.size(); ++index) {
        const auto& column = definition.columns[index];
        if (column.column_number != index) {
            unsupported_column_write(file,
                                     table,
                                     column,
                                     "Row writing requires contiguous column numbers");
        }
        if (jet4_is_boolean_type(column.type)) {
            // BOOLEAN values live in the row NULL mask and occupy no fixed data bytes.
            if ((column.flags & 0x01) == 0 || column.length != 1 || column.fixed_data_offset != 0) {
                unsupported_column_write(file,
                                         table,
                                         column,
                                         "BOOLEAN column has an unsupported Jet4 storage layout");
            }
            continue;
        }
        if (preserve_raw) {
            if ((column.flags & 1) != 0) {
                data_size = std::max(data_size, static_cast<std::uint64_t>(column.fixed_data_offset) + column.length);
            } else {
                if (column.variable_table_index >= variable_columns.size() ||
                    variable_columns[column.variable_table_index] != nullptr) {
                    unsupported_column_write(file, table, column, "Invalid catalog variable-column layout");
                }
                variable_columns[column.variable_table_index] = &column;
            }
            continue;
        }
        // An ACE complex column stores a 4-byte fixed foreign key in the row.
        if (column.type == 0x12) {
            if ((column.flags & 0x01) == 0 || column.length != 4 ||
                column.fixed_data_offset != data_size) {
                unsupported_column_write(file, table, column,
                                         "Complex column has an unsupported Jet4 storage layout");
            }
            data_size += 4;
            continue;
        }
        // EXT_DATE_TIME (0x14) is a fixed 42-byte ASCII cell.
        if (column.type == 0x14) {
            if ((column.flags & 0x01) == 0 || column.length != 42 ||
                column.fixed_data_offset != data_size) {
                unsupported_column_write(file, table, column,
                                         "Extended date-time column has an unsupported storage layout");
            }
            data_size += 42;
            continue;
        }
        // A calculated column is stored as a variable-length cell (its wrapped result).
        if (column.calculated && (column.flags & 0x01) == 0) {
            if (column.variable_table_index >= variable_columns.size() ||
                variable_columns[column.variable_table_index] != nullptr) {
                unsupported_column_write(file, table, column, "Calculated column has an invalid variable slot");
            }
            variable_columns[column.variable_table_index] = &column;
            continue;
        }
        const auto* fixed_type = jet4_fixed_type(column.type);
        const auto* variable_type = jet4_variable_type(column.type);
        if ((fixed_type == nullptr) == (variable_type == nullptr)) {
            unsupported_column_write(file, table, column, "Row writing encountered an unsupported column type");
        }
        if (fixed_type != nullptr) {
            // A fixed-width type may still be stored as a variable-length column (seen in ACE flat
            // tables); it then occupies a variable-table slot like TEXT/BINARY.
            if ((column.flags & 0x01) == 0) {
                if (column.length != fixed_type->byte_size ||
                    column.variable_table_index >= variable_columns.size() ||
                    variable_columns[column.variable_table_index] != nullptr) {
                    unsupported_column_write(file,
                                             table,
                                             column,
                                             "Fixed column has an unsupported Jet4 storage layout");
                }
                variable_columns[column.variable_table_index] = &column;
                continue;
            }
            if (column.length != fixed_type->byte_size) {
                unsupported_column_write(file,
                                         table,
                                         column,
                                         "Fixed column has an unsupported Jet4 storage layout");
            }
            if (column.fixed_data_offset != data_size) {
                unsupported_column_write(file,
                                         table,
                                         column,
                                         "Row writing requires contiguous fixed-column offsets");
            }
            data_size += column.length;
            continue;
        }

        const bool long_value_type = jet4_is_long_value_type(variable_type->public_type);
        if ((column.flags & 0x01) != 0 || column.variable_table_index >= variable_columns.size() ||
            variable_columns[column.variable_table_index] != nullptr ||
            (long_value_type ? column.length != 0
                             : (column.length == 0 || column.length > variable_type->maximum_byte_size))) {
            unsupported_column_write(file,
                                     table,
                                     column,
                                     "Variable column has an unsupported Jet4 storage layout");
        }
        if (variable_type->public_type == DataType::text && column.length % 2 != 0) {
            unsupported_column_write(file, table, column, "TEXT column has an odd UTF-16 byte capacity");
        }
        variable_columns[column.variable_table_index] = &column;
    }
    // Deleted variable-length columns (indicated by an optimistic header count) leave unused slots
    // in the offset table; a dense schema with holes stays rejected as a malformed layout.
    const bool has_deleted_columns = definition.maximum_column_count > definition.columns.size();
    if (!has_deleted_columns &&
        std::any_of(variable_columns.begin(), variable_columns.end(),
                    [](const auto* column) { return column == nullptr; })) {
        unsupported_table_write(file, table.name, "Variable-column indexes are not contiguous");
    }
    return data_size;
}

static void append_u16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xff));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xff));
}

static std::int64_t encode_money(const PageFile& file,
                          const ReadableTableSchema& table,
                          const ColumnDefinition& column,
                          std::string_view text) {
    try {
        return jet4_money_scaled_value(text);
    } catch (const std::invalid_argument& error) {
        invalid_column_value(file, table, column, error.what());
    }
}

static std::array<std::uint8_t, 16> encode_guid(const PageFile& file,
                                        const ReadableTableSchema& table,
                                        const ColumnDefinition& column,
                                        std::string_view text) {
    try {
        return jet4_guid_bytes(text);
    } catch (const std::invalid_argument& error) {
        invalid_column_value(file, table, column, error.what());
    }
}

// Converts the ISO_LOCAL_DATE_TIME text the reader produces into the Access date serial Jet4
// stores, reporting malformed or out-of-range text against the column.
double encode_date_serial(const PageFile& file,
                          const ReadableTableSchema& table,
                          const ColumnDefinition& column,
                          std::string_view text) {
    std::string error;
    const auto serial = jet4_date_serial(text, &error);
    if (!serial) {
        invalid_column_value(file, table, column, error.c_str());
    }
    return *serial;
}

std::vector<std::uint8_t> encode_utf8_text(const PageFile& file,
                                           const ReadableTableSchema& table,
                                           const ColumnDefinition& column,
                                           const std::string& value,
                                           std::uint64_t maximum_code_units,
                                           const char* size_error) {
    std::u16string units;
    try {
        units = utf8_to_utf16(value, maximum_code_units, size_error);
    } catch (const std::invalid_argument& error) {
        invalid_column_value(file, table, column, error.what());
    }
    std::vector<std::uint8_t> encoded;
    encoded.reserve(units.size() * 2);
    for (const auto unit : units) {
        encoded.push_back(static_cast<std::uint8_t>(unit));
        encoded.push_back(static_cast<std::uint8_t>(unit >> 8));
    }
    return encoded;
}

std::vector<std::uint8_t> encode_memo_text(const PageFile& file,
                                          const ReadableTableSchema& table,
                                          const ColumnDefinition& column,
                                          const std::string& value) {
    return encode_utf8_text(file,
                            table,
                            column,
                            value,
                            static_cast<std::uint64_t>(long_value_length_mask) / 2,
                            "MEMO value exceeds the Jet4 long-value length limit");
}

EncodedRow encode_row(const PageFile& file,
                      const ReadableTableSchema& table,
                      const TableDefinition& definition,
                      const std::vector<Value>& values,
                      std::uint64_t fixed_data_size,
                      const EncodedTableRow* original,
                      const std::vector<std::uint8_t>* property_bytes,
                      bool catalog_object) {
    if (!original && values.size() != definition.columns.size()) {
        throw std::invalid_argument("Row value count does not match the table column count");
    }

    const std::uint64_t null_mask_size =
        (static_cast<std::uint64_t>(definition.maximum_column_count) + 7) / 8;
    std::vector<std::uint8_t> row(static_cast<std::size_t>(2 + fixed_data_size), 0);
    write_u16(row, 0, definition.maximum_column_count);
    std::vector<std::uint8_t> null_mask(static_cast<std::size_t>(null_mask_size), 0);
    std::vector<const ColumnDefinition*> variable_columns(definition.variable_column_count, nullptr);
    std::vector<std::optional<std::vector<std::uint8_t>>> variable_values(definition.variable_column_count);
    std::vector<std::optional<std::vector<std::uint8_t>>> long_value_payloads(definition.variable_column_count);

    for (std::size_t index = 0; index < definition.columns.size(); ++index) {
        const auto& column = definition.columns[index];
        if (original) {
            const auto& encoded = original->columns.at(index);
            bool present = encoded.bytes.has_value();
            if ((column.flags & 1) == 0) {
                variable_columns[column.variable_table_index] = &column;
                if (column.name == "LvProp" && column.type == 0x0b) {
                    present = !property_bytes->empty();
                    if (present) {
                        std::vector<std::uint8_t> long_value(12, 0);
                        constexpr std::size_t max_inline_long_value_size = 64;
                        if (property_bytes->size() <= max_inline_long_value_size) {
                            write_u32(long_value, 0, long_value_inline_flag |
                                                    static_cast<std::uint32_t>(property_bytes->size()));
                            long_value.insert(long_value.end(), property_bytes->begin(), property_bytes->end());
                        } else {
                            long_value_payloads[column.variable_table_index] = *property_bytes;
                        }
                        variable_values[column.variable_table_index] = std::move(long_value);
                    }
                } else {
                    variable_values[column.variable_table_index] = encoded.bytes;
                }
            } else if (jet4_is_boolean_type(column.type)) {
                present = encoded.boolean_value;
            } else if (present) {
                if (encoded.bytes->size() != column.length) {
                    invalid_column_value(file, table, column, "Invalid catalog fixed-column length");
                }
                std::copy(encoded.bytes->begin(), encoded.bytes->end(),
                          row.begin() + 2 + column.fixed_data_offset);
            }
            if (present) {
                null_mask[column.column_number / 8] |= static_cast<std::uint8_t>(1u << (column.column_number % 8));
            }
            continue;
        }
        // ACE complex columns store a 4-byte foreign key in the fixed data area. When a caller
        // writes an int32 key the cell holds that little-endian key; NULL clears the mask bit.
        if (column.type == 0x12 && (column.flags & 1) != 0) {
            const auto& value = values[index];
            if (std::holds_alternative<std::monostate>(value)) {
                continue;
            }
            const auto* key = std::get_if<std::int32_t>(&value);
            if (key == nullptr || column.length != 4 ||
                column.fixed_data_offset + 4 > fixed_data_size) {
                invalid_column_value(file, table, column,
                                     "Complex column value must be a 4-byte int32 foreign key");
            }
            const auto bits = static_cast<std::uint32_t>(*key);
            std::uint64_t at = 2 + column.fixed_data_offset;
            row[at++] = static_cast<std::uint8_t>(bits & 0xff);
            row[at++] = static_cast<std::uint8_t>((bits >> 8) & 0xff);
            row[at++] = static_cast<std::uint8_t>((bits >> 16) & 0xff);
            row[at++] = static_cast<std::uint8_t>((bits >> 24) & 0xff);
            null_mask[column.column_number / 8] |= static_cast<std::uint8_t>(1u << (column.column_number % 8));
            continue;
        }
        // EXT_DATE_TIME (0x14): a fixed 42-byte ASCII cell.
        if (column.type == 0x14 && (column.flags & 1) != 0) {
            const auto& value = values[index];
            if (std::holds_alternative<std::monostate>(value)) {
                continue;
            }
            const auto* date = std::get_if<DateTimeValue>(&value);
            if (date == nullptr) {
                invalid_column_value(file, table, column,
                                     "EXT_DATE_TIME column value must be a DateTimeValue");
            }
            std::vector<std::uint8_t> encoded;
            try {
                encoded = encode_extended_date_time(date->iso8601);
            } catch (const std::invalid_argument& error) {
                invalid_column_value(file, table, column, error.what());
            }
            if (encoded.size() != column.length || column.fixed_data_offset + column.length > fixed_data_size) {
                invalid_column_value(file, table, column, "EXT_DATE_TIME column length mismatch");
            }
            std::copy(encoded.begin(), encoded.end(), row.begin() + 2 + column.fixed_data_offset);
            null_mask[column.column_number / 8] |= static_cast<std::uint8_t>(1u << (column.column_number % 8));
            continue;
        }
        // A calculated column stores its pre-encoded cell as a BlobValue in the variable slot.
        if (column.calculated && (column.flags & 0x01) == 0) {
            const auto& value = values[index];
            if (std::holds_alternative<std::monostate>(value)) {
                continue;
            }
            const auto* blob = std::get_if<BlobValue>(&value);
            if (blob == nullptr || column.variable_table_index >= variable_values.size()) {
                invalid_column_value(file, table, column, "Calculated column value is not pre-encoded");
            }
            variable_columns[column.variable_table_index] = &column;
            variable_values[column.variable_table_index] = blob->bytes;
            null_mask[column.column_number / 8] |= static_cast<std::uint8_t>(1u << (column.column_number % 8));
            continue;
        }
        const auto* variable_type = jet4_variable_type(column.type);
        if (variable_type != nullptr || (jet4_fixed_type(column.type) != nullptr && (column.flags & 0x01) == 0)) {
            variable_columns[column.variable_table_index] = &column;
        }
        const auto& value = values[index];
        if (std::holds_alternative<std::monostate>(value)) {
            if (column.nullable != std::optional<bool>(true)) {
                DatabaseErrorContext context;
                context.table_name = table.name;
                context.column_number = column.column_number;
                context.column_name = column.name;
                throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                                    "Cannot insert NULL into a column that is not known to be nullable",
                                    file.path(),
                                    table.definition_page_number,
                                    std::move(context));
            }
            continue;
        }

        if (jet4_is_boolean_type(column.type)) {
            // A BOOLEAN is stored as a single NULL mask bit: set means TRUE, clear means FALSE.
            // Jet cannot distinguish a NULL boolean from FALSE, so both encode identically.
            const auto* boolean_value = std::get_if<bool>(&value);
            if (boolean_value == nullptr) {
                invalid_column_value(file, table, column, "Row value does not match its BOOLEAN column type");
            }
            if (*boolean_value) {
                null_mask[column.column_number / 8] |=
                    static_cast<std::uint8_t>(1u << (column.column_number % 8));
            }
            continue;
        }

        if (catalog_object && column.type == 0x08 && (column.flags & 1) != 0 && column.length == 8) {
            const auto* serial = std::get_if<double>(&value);
            if (!serial) {
                invalid_column_value(file, table, column, "Catalog date requires an Access date serial");
            }
            std::uint64_t bits;
            std::memcpy(&bits, serial, sizeof(bits));
            write_u64(row, 2 + column.fixed_data_offset, bits);
            null_mask[column.column_number / 8] |= static_cast<std::uint8_t>(1u << (column.column_number % 8));
            continue;
        }
        const auto* fixed_type = jet4_fixed_type(column.type);
        if (fixed_type != nullptr && (column.flags & 0x01) == 0) {
            // Fixed-width type stored as a variable-length column (ACE flat-table keys): encode the
            // value into a byte vector in the column's variable-table slot.
            if (column.variable_table_index >= variable_values.size()) {
                invalid_column_value(file, table, column, "Variable column index is out of range");
            }
            std::vector<std::uint8_t> bytes(column.length, 0);
            bool encoded = false;
            switch (column.type) {
                case jet4_byte_type_code:
                    if (const auto* v = std::get_if<std::int8_t>(&value)) { bytes[0] = static_cast<std::uint8_t>(*v); encoded = true; }
                    break;
                case jet4_short_type_code:
                    if (const auto* v = std::get_if<std::int16_t>(&value)) { write_u16(bytes, 0, static_cast<std::uint16_t>(*v)); encoded = true; }
                    break;
                case jet4_long_type_code:
                    if (const auto* v = std::get_if<std::int32_t>(&value)) { write_u32(bytes, 0, static_cast<std::uint32_t>(*v)); encoded = true; }
                    break;
                case jet4_big_int_type_code:
                    if (const auto* v = std::get_if<std::int64_t>(&value)) { write_u64(bytes, 0, static_cast<std::uint64_t>(*v)); encoded = true; }
                    break;
                case jet4_money_type_code:
                    if (const auto* v = std::get_if<DecimalValue>(&value)) {
                        write_u64(bytes, 0, static_cast<std::uint64_t>(encode_money(file, table, column, v->text)));
                        encoded = true;
                    }
                    break;
                case jet4_float_type_code:
                    if (const auto* v = std::get_if<float>(&value)) { std::uint32_t bits = 0; std::memcpy(&bits, v, sizeof(bits)); write_u32(bytes, 0, bits); encoded = true; }
                    break;
                case jet4_double_type_code:
                    if (const auto* v = std::get_if<double>(&value)) { std::uint64_t bits = 0; std::memcpy(&bits, v, sizeof(bits)); write_u64(bytes, 0, bits); encoded = true; }
                    break;
                case jet4_date_type_code:
                    if (const auto* v = std::get_if<DateTimeValue>(&value)) {
                        const double serial = encode_date_serial(file, table, column, v->iso8601);
                        std::uint64_t bits = 0; std::memcpy(&bits, &serial, sizeof(bits)); write_u64(bytes, 0, bits); encoded = true;
                    }
                    break;
                case jet4_guid_type_code:
                    if (const auto* v = std::get_if<GuidValue>(&value)) {
                        const auto guid = encode_guid(file, table, column, v->text);
                        std::copy(guid.begin(), guid.end(), bytes.begin());
                        encoded = true;
                    }
                    break;
                default:
                    break;
            }
            if (!encoded) {
                invalid_column_value(file, table, column, "Row value does not match its fixed column type");
            }
            variable_values[column.variable_table_index] = std::move(bytes);
            null_mask[column.column_number / 8] |= static_cast<std::uint8_t>(1u << (column.column_number % 8));
            continue;
        }
        if (fixed_type != nullptr) {
            const std::uint64_t value_offset = 2 + column.fixed_data_offset;
            if (column.fixed_data_offset > fixed_data_size ||
                column.length > fixed_data_size - column.fixed_data_offset) {
                throw_table_error(DatabaseErrorCode::corrupted_file,
                                  file,
                                  table.name,
                                  "Fixed column extends beyond its fixed row data",
                                  table.definition_page_number);
            }

            bool value_encoded = false;
            switch (column.type) {
                case jet4_byte_type_code:
                    if (const auto* byte_value = std::get_if<std::int8_t>(&value)) {
                        row[value_offset] = static_cast<std::uint8_t>(*byte_value);
                        value_encoded = true;
                    }
                    break;
                case jet4_short_type_code:
                    if (const auto* short_value = std::get_if<std::int16_t>(&value)) {
                        write_u16(row, value_offset, static_cast<std::uint16_t>(*short_value));
                        value_encoded = true;
                    }
                    break;
                case jet4_long_type_code:
                    if (const auto* long_value = std::get_if<std::int32_t>(&value)) {
                        write_u32(row, value_offset, static_cast<std::uint32_t>(*long_value));
                        value_encoded = true;
                    }
                    break;
                case jet4_big_int_type_code:
                    if (const auto* big_value = std::get_if<std::int64_t>(&value)) {
                        write_u64(row, value_offset, static_cast<std::uint64_t>(*big_value));
                        value_encoded = true;
                    }
                    break;
                case jet4_money_type_code:
                    if (const auto* money_value = std::get_if<DecimalValue>(&value)) {
                        const std::int64_t scaled_value = encode_money(file, table, column, money_value->text);
                        write_u64(row, value_offset, static_cast<std::uint64_t>(scaled_value));
                        value_encoded = true;
                    }
                    break;
                case jet4_float_type_code:
                    if (const auto* float_value = std::get_if<float>(&value)) {
                        std::uint32_t bits = 0;
                        std::memcpy(&bits, float_value, sizeof(bits));
                        write_u32(row, value_offset, bits);
                        value_encoded = true;
                    }
                    break;
                case jet4_double_type_code:
                    if (const auto* double_value = std::get_if<double>(&value)) {
                        std::uint64_t bits = 0;
                        std::memcpy(&bits, double_value, sizeof(bits));
                        write_u64(row, value_offset, bits);
                        value_encoded = true;
                    }
                    break;
                case jet4_date_type_code:
                    if (const auto* date_value = std::get_if<DateTimeValue>(&value)) {
                        const double serial = encode_date_serial(file, table, column, date_value->iso8601);
                        std::uint64_t bits = 0;
                        std::memcpy(&bits, &serial, sizeof(bits));
                        write_u64(row, value_offset, bits);
                        value_encoded = true;
                    }
                    break;
                case jet4_guid_type_code:
                    if (const auto* guid_value = std::get_if<GuidValue>(&value)) {
                        const auto encoded = encode_guid(file, table, column, guid_value->text);
                        std::copy(encoded.begin(), encoded.end(), row.begin() + value_offset);
                        value_encoded = true;
                    }
                    break;
                default:
                    break;
            }
            if (!value_encoded) {
                invalid_column_value(file,
                                     table,
                                     column,
                                     "Row value does not match its fixed column type");
            }
        } else if (variable_type != nullptr) {
            if (column.variable_table_index >= variable_values.size()) {
                throw_table_error(DatabaseErrorCode::corrupted_file,
                                  file,
                                  table.name,
                                  "Variable column index exceeds its table definition",
                                  table.definition_page_number);
            }
            if (variable_type->public_type == DataType::text) {
                const auto* text_value = std::get_if<std::string>(&value);
                if (text_value == nullptr) {
                    invalid_column_value(file, table, column, "Row value does not match its TEXT column type");
                }
                auto encoded = encode_utf8_text(file,
                                                table,
                                                column,
                                                *text_value,
                                                column.length / 2,
                                                "TEXT value exceeds the column's byte limit");
                if (encoded.size() > column.length) {
                    invalid_column_value(file, table, column, "TEXT value exceeds the column's byte limit");
                }
                variable_values[column.variable_table_index] = std::move(encoded);
            } else if (variable_type->public_type == DataType::binary ||
                       variable_type->public_type == DataType::big_binary) {
                const auto* binary_value = std::get_if<BlobValue>(&value);
                if (binary_value == nullptr) {
                    invalid_column_value(file, table, column, "Row value does not match its BINARY column type");
                }
                if (binary_value->bytes.size() > column.length) {
                    invalid_column_value(file, table, column, "BINARY value exceeds the column's byte limit");
                }
                variable_values[column.variable_table_index] = binary_value->bytes;
            } else if (variable_type->public_type == DataType::numeric) {
                const auto* decimal_value = std::get_if<DecimalValue>(&value);
                if (decimal_value == nullptr) {
                    invalid_column_value(file, table, column, "Row value does not match its NUMERIC column type");
                }
                std::array<std::uint8_t, 17> encoded;
                try {
                    encoded = jet4_numeric_bytes(decimal_value->text, column.precision, column.scale);
                } catch (const std::invalid_argument& error) {
                    invalid_column_value(file, table, column, error.what());
                }
                variable_values[column.variable_table_index] =
                    std::vector<std::uint8_t>(encoded.begin(), encoded.end());
            } else if (variable_type->public_type == DataType::memo ||
                       variable_type->public_type == DataType::ole) {
                std::vector<std::uint8_t> long_value;
                if (variable_type->public_type == DataType::memo) {
                    const auto* memo_value = std::get_if<MemoValue>(&value);
                    if (memo_value == nullptr) {
                        invalid_column_value(file, table, column, "Row value does not match its MEMO column type");
                    }
                    long_value = memo_value->raw_bytes.empty()
                                     ? encode_memo_text(file, table, column, memo_value->text)
                                     : memo_value->raw_bytes;
                } else {
                    const auto* binary_value = std::get_if<BlobValue>(&value);
                    if (binary_value == nullptr) {
                        invalid_column_value(file, table, column, "Row value does not match its OLE column type");
                    }
                    long_value = binary_value->bytes;
                }
                if (long_value.size() > long_value_length_mask) {
                    invalid_column_value(file, table, column, "Long-value data exceeds the Jet4 length limit");
                }
                std::vector<std::uint8_t> definition_bytes(12, 0);
                if (long_value.empty()) {
                    write_u32(definition_bytes, 0, long_value_inline_flag);
                } else {
                    long_value_payloads[column.variable_table_index] = std::move(long_value);
                }
                variable_values[column.variable_table_index] = std::move(definition_bytes);
            } else {
                invalid_column_value(file, table, column, "Row value uses an unsupported Jet4 variable column type");
            }
        } else {
            invalid_column_value(file, table, column, "Row value uses an unsupported Jet4 column type");
        }
        null_mask[column.column_number / 8] |=
            static_cast<std::uint8_t>(1u << (column.column_number % 8));
    }

    std::vector<std::uint16_t> variable_offsets;
    if (!variable_columns.empty()) {
        variable_offsets.resize(variable_columns.size());
        for (std::size_t index = 0; index < variable_columns.size(); ++index) {
            if (variable_columns[index] == nullptr) {
                // A deleted variable column: record the current offset so it spans no bytes.
                variable_offsets[index] = static_cast<std::uint16_t>(row.size());
                if (row.size() > std::numeric_limits<std::uint16_t>::max()) {
                    unsupported_table_write(file, table.name, "Encoded row exceeds Jet4 variable-column offset limits");
                }
                continue;
            }
            if (row.size() > std::numeric_limits<std::uint16_t>::max()) {
                unsupported_table_write(file, table.name, "Encoded row exceeds Jet4 variable-column offset limits");
            }
            variable_offsets[index] = static_cast<std::uint16_t>(row.size());
            if (variable_values[index]) {
                row.insert(row.end(), variable_values[index]->begin(), variable_values[index]->end());
            }
        }
        if (row.size() > std::numeric_limits<std::uint16_t>::max()) {
            unsupported_table_write(file, table.name, "Encoded row exceeds Jet4 variable-column offset limits");
        }
        append_u16(row, static_cast<std::uint16_t>(row.size()));
        for (auto offset = variable_offsets.rbegin(); offset != variable_offsets.rend(); ++offset) {
            append_u16(row, *offset);
        }
        append_u16(row, definition.variable_column_count);
    }

    row.insert(row.end(), null_mask.begin(), null_mask.end());
    EncodedRow encoded{std::move(row), {}};
    for (std::size_t index = 0; index < long_value_payloads.size(); ++index) {
        if (!long_value_payloads[index]) {
            continue;
        }
        encoded.pending_long_values.push_back({variable_columns[index]->column_number,
                                               variable_offsets[index],
                                               std::move(*long_value_payloads[index])});
    }
    return encoded;
}

}  // namespace rea_jackcess::detail

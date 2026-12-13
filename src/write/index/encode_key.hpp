#pragma once

#include "write/row/errors.hpp"
#include "write/jet4_index_entry.hpp"
#include "value/jet4_value.hpp"
#include <type_traits>

namespace rea_jackcess::detail {

/// Builds a truncated key and counts null components. Encoded MEMO values need source_row.
template <typename ColumnValue>
EncodedIndexKey encode_row_index_key(const PageFile& file, const ReadableTableSchema& table,
                                    const TableDefinition& definition, const PhysicalIndexDefinition& index,
                                    const std::vector<ColumnValue>& values,
                                    const EncodedTableRow* source_row = nullptr) {
    EncodedIndexKey key;
    for (const auto& indexed : index.columns) {
        const auto number = indexed.column_number;
        if (number >= values.size()) {
            throw_table_error(DatabaseErrorCode::corrupted_file, file, table.name,
                              "Indexed column is outside the encoded row", table.definition_page_number);
        }
        try {
            const auto& column = definition.columns.at(number);
            std::vector<std::uint8_t> part;
            if constexpr (std::is_same_v<ColumnValue, EncodedColumnValue>) {
                if (column.type == 0x0c) {
                    if (source_row == nullptr) {
                        unsupported_table_write(file, table.name,
                                                "MEMO index maintenance requires its source row");
                    }
                    part = encode_jet4_index_key(column,
                                                 decode_jet4_value(file, table.name, *source_row, column),
                                                 !indexed.ascending);
                } else {
                    part = encode_jet4_index_key(column, values[number], !indexed.ascending);
                }
            } else {
                part = encode_jet4_index_key(column, values[number], !indexed.ascending);
            }
            if (part.size() == 1 && (part.front() == 0x00 || part.front() == 0xff)) {
                ++key.null_count;
            }
            key.bytes.insert(key.bytes.end(), part.begin(), part.end());
        } catch (const std::invalid_argument& error) {
            unsupported_table_write(file, table.name, error.what());
        }
    }
    key.bytes = truncate_jet4_index_key(std::move(key.bytes));
    return key;
}

}  // namespace rea_jackcess::detail

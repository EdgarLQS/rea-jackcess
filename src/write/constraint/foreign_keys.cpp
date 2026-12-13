#include "catalog/row_reader.hpp"
#include "catalog/table_definition.hpp"
#include "index/index_cursor.hpp"
#include "page/page_writer.hpp"
#include "value/jet4_value.hpp"
#include "write/constraint/foreign_keys.hpp"
#include "write/jet4_index_entry.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/row/errors.hpp"
#include "write/row/table_layout.hpp"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace rea_jackcess::detail {

// Foreign key descriptors come from the file, so both the index data number and the
// referenced column numbers need a range check before they index a catalog vector.
static const PhysicalIndexDefinition& foreign_physical_index(const PageFile& file,
                                                      const std::string& table_name,
                                                      const TableDefinition& definition,
                                                      std::uint32_t index_data_number) {
    if (index_data_number >= definition.physical_indexes.size()) {
        throw_table_error(DatabaseErrorCode::corrupted_file, file, table_name,
                          "Foreign key references an index data number outside the index block");
    }
    return definition.physical_indexes[index_data_number];
}

static const ColumnDefinition& foreign_index_column(const PageFile& file, const std::string& table_name,
                                             const TableDefinition& definition,
                                             std::uint16_t column_number) {
    if (column_number >= definition.columns.size()) {
        throw_table_error(DatabaseErrorCode::corrupted_file, file, table_name,
                          "Foreign key index references a column outside the table definition");
    }
    return definition.columns[column_number];
}

std::vector<Value> decode_row_values(const PageFile& file, const ReadableTableSchema& table,
                                     const TableDefinition& definition, const EncodedTableRow& row) {
    std::vector<Value> values;
    values.reserve(definition.columns.size());
    for (const auto& column : definition.columns) {
        values.push_back(decode_jet4_value(file, table.name, row, column));
    }
    return values;
}

void validate_foreign_keys(const PageFile& file, const TableSchemaCatalog& schema,
                           const ReadableTableSchema& table, const TableDefinition& definition,
                           const EncodedTableRow* old_row, const std::vector<Value>* new_values) {
    constexpr std::uint8_t foreign_index_type = 2;
    constexpr std::uint8_t foreign_parent_type = 1;
    constexpr std::uint8_t foreign_child_type = 2;
    for (const auto& link : definition.indexes) {
        if (link.type != foreign_index_type || link.referenced_index_number < 0) {
            continue;
        }
        const bool parent = link.referenced_index_type == foreign_parent_type;
        if (!parent && link.referenced_index_type != foreign_child_type) {
            throw_table_error(DatabaseErrorCode::corrupted_file, file, table.name,
                              "Foreign key has an invalid endpoint type");
        }
        if ((parent && old_row == nullptr) || (!parent && new_values == nullptr)) {
            continue;
        }
        const auto target = std::find_if(schema.tables.begin(), schema.tables.end(), [&](const auto& other) {
            return other.definition_page_number == link.referenced_table_page_number && !other.is_linked;
        });
        if (target == schema.tables.end()) {
            unsupported_table_write(file, table.name, "Foreign key references an unavailable local table");
        }
        const auto& target_definition = target->definition;
        const auto reciprocal = std::find_if(target_definition.indexes.begin(), target_definition.indexes.end(),
                                            [&](const auto& other) {
            return other.index_number == static_cast<std::uint32_t>(link.referenced_index_number);
        });
        if (reciprocal == target_definition.indexes.end() ||
            reciprocal->type != foreign_index_type ||
            reciprocal->referenced_index_type != (parent ? foreign_child_type : foreign_parent_type) ||
            reciprocal->referenced_table_page_number != table.definition_page_number ||
            reciprocal->referenced_index_number != static_cast<std::int32_t>(link.index_number)) {
            throw_table_error(DatabaseErrorCode::corrupted_file, file, table.name,
                              "Foreign key reciprocal index is missing or inconsistent");
        }
        const auto& local_index =
            foreign_physical_index(file, table.name, definition, link.index_data_number);
        const auto& target_index = foreign_physical_index(
            file, table.name, target_definition, reciprocal->index_data_number);
        if (local_index.columns.empty() || local_index.columns.size() != target_index.columns.size()) {
            throw_table_error(DatabaseErrorCode::corrupted_file, file, table.name,
                              "Foreign key index column counts are inconsistent");
        }
        const auto target_key = [&](bool old) {
            EncodedIndexKey key;
            for (std::size_t i = 0; i < local_index.columns.size(); ++i) {
                const auto& local_column = foreign_index_column(
                    file, table.name, definition, local_index.columns[i].column_number);
                const auto& indexed = target_index.columns[i];
                const auto target_column = std::find_if(target_definition.columns.begin(),
                                                        target_definition.columns.end(), [&](const auto& column) {
                    return column.column_number == indexed.column_number;
                });
                if (target_column == target_definition.columns.end() || local_column.type != target_column->type) {
                    throw_table_error(DatabaseErrorCode::corrupted_file, file, table.name,
                                      "Foreign key index column types differ");
                }

                const auto value = old ? decode_jet4_value(file, table.name, *old_row, local_column)
                                       : new_values->at(local_column.column_number);
                if (std::holds_alternative<std::monostate>(value)) {
                    ++key.null_count;
                }
                try {
                    const auto part = encode_jet4_index_key(*target_column, value, !indexed.ascending);
                    key.bytes.insert(key.bytes.end(), part.begin(), part.end());
                } catch (const std::invalid_argument& error) {
                    unsupported_table_write(file, table.name, error.what());
                }
            }
            key.bytes = truncate_jet4_index_key(std::move(key.bytes));
            return key;
        };
        const auto key = target_key(parent);
        if (!parent && key.null_count == local_index.columns.size()) {
            continue;
        }
        if (old_row != nullptr && new_values != nullptr &&
            key.bytes == target_key(!parent).bytes) {
            continue;
        }
        IndexEntryCursor cursor(file, target->name, target->definition_page_number,
                                target_index.root_page_number, key.bytes);
        const auto entry = cursor.next_entry();
        const bool found = entry && entry->key == key.bytes;
        if (parent && found) {
            const bool cascades = new_values != nullptr ? (link.cascade_updates_flags & 0x01) != 0
                                                       : (link.cascade_deletes_flags & 0x03) != 0;
            if (cascades) {
                // The dependent rows are rewritten after this row is stored, so the preflight
                // check only has to confirm that the relationship allows it.
                continue;
            }
            throw_table_error(DatabaseErrorCode::constraint_violation, file, table.name,
                              "Foreign key prevents changing a key referenced by dependent rows");
        }
        if (!parent && !found) {
            throw_table_error(DatabaseErrorCode::constraint_violation, file, table.name,
                              "Foreign key has no matching parent row");
        }
    }
}

// Applies the cascade actions that the parent side of each local relationship declares. It runs
// after the parent row has been written or deleted, so a failure part way through leaves the
// file without those later cascades; this writer still has no transaction support.
void cascade_parent_dependents(Jet4WriteContext& context,
                               std::size_t table_index,
                               const std::vector<Value>& old_values,
                               const std::vector<Value>* new_values) {
    constexpr std::uint8_t foreign_index_type = 2;
    constexpr std::uint8_t foreign_parent_type = 1;
    constexpr std::uint8_t cascade_flag = 0x01;
    constexpr std::uint8_t cascade_null_flag = 0x02;
    constexpr int maximum_cascade_depth = 16;
    static thread_local int cascade_depth = 0;
    if (cascade_depth >= maximum_cascade_depth) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Foreign key cascade exceeded the supported depth",
                            context.file.path());
    }
    struct DepthGuard {
        int& depth;
        explicit DepthGuard(int& value) : depth(value) { ++depth; }
        ~DepthGuard() { --depth; }
    } guard(cascade_depth);

    const auto& table = context.schema.tables.at(table_index);
    const PageFile file = PageFile::open(context.file.path());
    const TableDefinition definition = read_current_table_definition(file, table);
    for (const auto& link : definition.indexes) {
        if (link.type != foreign_index_type || link.referenced_index_type != foreign_parent_type ||
            link.referenced_index_number < 0) {
            continue;
        }
        const bool updating = new_values != nullptr;
        const bool cascades = updating ? (link.cascade_updates_flags & cascade_flag) != 0
                                       : (link.cascade_deletes_flags & cascade_flag) != 0;
        const bool nulls_on_delete = !updating && (link.cascade_deletes_flags & cascade_null_flag) != 0;
        if (!cascades && !nulls_on_delete) {
            continue;
        }
        const auto child = std::find_if(context.schema.tables.begin(), context.schema.tables.end(),
                                        [&](const auto& other) {
            return other.definition_page_number == link.referenced_table_page_number && !other.is_linked;
        });
        if (child == context.schema.tables.end()) {
            unsupported_table_write(file, table.name, "Foreign key references an unavailable local table");
        }
        const auto child_position = static_cast<std::size_t>(child - context.schema.tables.begin());
        const TableDefinition child_definition = read_current_table_definition(file, *child);
        const auto reciprocal = std::find_if(child_definition.indexes.begin(),
                                            child_definition.indexes.end(), [&](const auto& other) {
            return other.index_number == static_cast<std::uint32_t>(link.referenced_index_number);
        });
        if (reciprocal == child_definition.indexes.end() || reciprocal->type != foreign_index_type) {
            throw_table_error(DatabaseErrorCode::corrupted_file, file, table.name,
                              "Foreign key reciprocal index is missing or inconsistent");
        }
        const auto& local_index =
            foreign_physical_index(file, table.name, definition, link.index_data_number);
        const auto& child_index =
            foreign_physical_index(file, table.name, child_definition, reciprocal->index_data_number);
        if (local_index.columns.empty() || local_index.columns.size() != child_index.columns.size()) {
            throw_table_error(DatabaseErrorCode::corrupted_file, file, table.name,
                              "Foreign key index column counts are inconsistent");
        }
        EncodedIndexKey key;
        for (std::size_t i = 0; i < local_index.columns.size(); ++i) {
            const auto& local_column = foreign_index_column(file, table.name, definition,
                                                           local_index.columns[i].column_number);
            const auto& indexed = child_index.columns[i];
            const auto child_column = std::find_if(child_definition.columns.begin(),
                                                   child_definition.columns.end(), [&](const auto& column) {
                return column.column_number == indexed.column_number;
            });
            if (child_column == child_definition.columns.end() || local_column.type != child_column->type) {
                throw_table_error(DatabaseErrorCode::corrupted_file, file, table.name,
                                  "Foreign key index column types differ");
            }
            const Value& value = old_values.at(local_column.column_number);
            if (std::holds_alternative<std::monostate>(value)) {
                ++key.null_count;
            }
            try {
                const auto part = encode_jet4_index_key(*child_column, value, !indexed.ascending);
                key.bytes.insert(key.bytes.end(), part.begin(), part.end());
            } catch (const std::invalid_argument& error) {
                unsupported_table_write(file, table.name, error.what());
            }
        }
        key.bytes = truncate_jet4_index_key(std::move(key.bytes));
        if (key.null_count == local_index.columns.size()) {
            continue;
        }
        std::vector<RowId> dependent_rows;
        IndexEntryCursor cursor(file,
                                child->name,
                                child->definition_page_number,
                                child_index.root_page_number,
                                key.bytes);
        while (const auto entry = cursor.next_entry()) {
            if (entry->key != key.bytes) {
                break;
            }
            dependent_rows.push_back({entry->row.page_number, entry->row.row_number});
        }
        for (const auto& dependent : dependent_rows) {
            if (!updating && cascades) {
                delete_jet4_row(context, child_position, dependent);
                continue;
            }
            const PageFile current = PageFile::open(context.file.path());
            const TableDefinition current_child = read_current_table_definition(current, *child);
            TableRowReader reader(current, child->name, current_child);
            const EncodedTableRow row = reader.read_at(dependent.page_number, dependent.row_number);
            auto values = decode_row_values(current, *child, current_child, row);
            for (std::size_t i = 0; i < child_index.columns.size(); ++i) {
                const auto column_number = child_index.columns[i].column_number;
                if (column_number >= values.size()) {
                    throw_table_error(DatabaseErrorCode::corrupted_file, current, child->name,
                                      "Foreign key index references a column outside the table definition");
                }
                values[column_number] = nulls_on_delete
                                            ? Value{}
                                            : new_values->at(local_index.columns[i].column_number);
            }
            update_jet4_row(context, child_position, dependent, values);
        }
    }
}

}  // namespace rea_jackcess::detail

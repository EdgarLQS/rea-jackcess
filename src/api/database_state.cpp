#include "database_internal.hpp"
#include "catalog/complex_column.hpp"
#include "format/jet_format.hpp"
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace rea_jackcess {

namespace detail {

DataType public_data_type(std::uint8_t type_code) {
    switch (type_code) {
        case 0x01:
            return DataType::boolean;
        case 0x02:
            return DataType::byte;
        case 0x03:
            return DataType::int16;
        case 0x04:
            return DataType::int32;
        case 0x05:
            return DataType::money;
        case 0x06:
            return DataType::float32;
        case 0x07:
            return DataType::float64;
        case 0x08:
            return DataType::short_date_time;
        case 0x09:
            return DataType::binary;
        case 0x0a:
            return DataType::text;
        case 0x0b:
            return DataType::ole;
        case 0x0c:
            return DataType::memo;
        case 0x0f:
            return DataType::guid;
        case 0x10:
            return DataType::numeric;
        case 0x11:
            return DataType::big_binary;
        case 0x12:
            return DataType::complex;
        case 0x13:
            return DataType::int64;
        case 0x14:
            return DataType::extended_date_time;
        default:
            return DataType::unknown;
    }
}

std::vector<ColumnInfo> public_columns(const detail::TableDefinition& definition) {
    std::vector<ColumnInfo> result;
    result.reserve(definition.columns.size());
    for (const auto& column : definition.columns) {
        result.push_back({column.name,
                          public_data_type(column.calculated_result_type.value_or(column.type)),
                          column.type,
                          column.length,
                          column.precision,
                          column.scale,
                          (column.flags & 0x01) != 0,
                          column.calculated,
                          column.nullable,
                          column.complex_type_id,
                          column.complex_value_foreign_key});
    }
    return result;
}

std::vector<IndexInfo> public_indexes(const detail::TableDefinition& definition) {
    constexpr std::uint8_t unique_index_flag = 0x01;
    constexpr std::uint8_t ignore_nulls_index_flag = 0x02;
    constexpr std::uint8_t required_index_flag = 0x08;
    constexpr std::uint8_t primary_key_index_type = 0x01;
    constexpr std::uint8_t foreign_key_index_type = 0x02;
    constexpr std::uint8_t cascade_flag = 0x01;
    constexpr std::uint8_t cascade_null_flag = 0x02;

    std::vector<bool> physical_is_primary(definition.physical_indexes.size(), false);
    for (const auto& index : definition.indexes) {
        if (index.type == primary_key_index_type) {
            physical_is_primary[index.index_data_number] = true;
        }
    }

    std::vector<IndexInfo> indexes;
    indexes.reserve(definition.indexes.size());
    for (const auto& index : definition.indexes) {
        const auto& physical = definition.physical_indexes[index.index_data_number];
        IndexInfo result{
            index.name,
            index.index_number,
            index.index_data_number,
            {},
            physical.root_page_number,
            physical.unique_entry_count,
            physical.flags,
            physical_is_primary[index.index_data_number] || (physical.flags & unique_index_flag) != 0,
            (physical.flags & ignore_nulls_index_flag) != 0,
            (physical.flags & required_index_flag) != 0,
            index.type == primary_key_index_type,
            index.type == foreign_key_index_type,
            std::nullopt,
            std::nullopt,
            std::nullopt,
            (index.cascade_updates_flags & cascade_flag) != 0,
            (index.cascade_deletes_flags & cascade_flag) != 0,
            (index.cascade_deletes_flags & cascade_null_flag) != 0,
        };
        result.columns.reserve(physical.columns.size());
        for (const auto& indexed_column : physical.columns) {
            const auto column = std::find_if(definition.columns.begin(), definition.columns.end(), [&](const auto& candidate) {
                return candidate.column_number == indexed_column.column_number;
            });
            if (column == definition.columns.end()) {
                throw std::logic_error("Index references a column absent from its table definition");
            }
            result.columns.push_back({column->name, indexed_column.column_number, indexed_column.ascending});
        }
        if (result.foreign_key && index.referenced_index_number >= 0) {
            result.referenced_index_type = index.referenced_index_type;
            result.referenced_index_number = static_cast<std::uint32_t>(index.referenced_index_number);
            result.referenced_table_page_number = index.referenced_table_page_number;
        }
        indexes.push_back(std::move(result));
    }
    return indexes;
}

const detail::DatabaseState& checked_state(const std::shared_ptr<detail::DatabaseState>& state) {
    if (!state) {
        throw std::logic_error("Database has no state; it may have been moved from");
    }
    return *state;
}

const detail::TableState& checked_state(const std::shared_ptr<detail::TableState>& state) {
    if (!state) {
        throw std::logic_error("Table has no state; it may have been moved from");
    }
    return *state;
}

namespace {

ComplexColumnType public_complex_column_type(ComplexColumnKind type) {
    switch (type) {
        case ComplexColumnKind::multi_value:
            return ComplexColumnType::multi_value;
        case ComplexColumnKind::attachment:
            return ComplexColumnType::attachment;
        case ComplexColumnKind::version_history:
            return ComplexColumnType::version_history;
        case ComplexColumnKind::unsupported:
            return ComplexColumnType::unsupported;
    }
    return ComplexColumnType::unsupported;
}

}

DatabaseState::DatabaseState(PageFile source_file,
                             TableSchemaCatalog source_schema,
                             bool source_writable,
                             std::optional<PageFileWriteLock> source_write_lock)
    : file(std::move(source_file)),
      schema(std::move(source_schema)),
      writable(source_writable),
      write_lock(std::move(source_write_lock)) {
    columns.reserve(schema.tables.size());
    column_validators.reserve(schema.tables.size());
    indexes.reserve(schema.tables.size());
    allow_auto_number_insert.assign(schema.tables.size(), false);
    for (const auto& table : schema.tables) {
        std::vector<ColumnInfo> table_columns;
        table_columns.reserve(table.definition.columns.size());
        for (const auto& column : table.definition.columns) {
            table_columns.push_back({column.name,
                                     public_data_type(column.calculated_result_type.value_or(column.type)),
                                     column.type,
                                     column.length,
                                     column.precision,
                                     column.scale,
                                     (column.flags & 0x01) != 0,
                                     column.calculated,
                                     column.nullable,
                                     column.complex_type_id,
                                     column.complex_value_foreign_key});
        }
        columns.push_back(std::move(table_columns));
        column_validators.emplace_back(table.definition.columns.size());
        indexes.push_back(public_indexes(table.definition));
    }
    diagnostics.reserve(schema.errors.size());
    for (const auto& error : schema.errors) {
        std::optional<std::string> table_name;
        if (!error.table_name.empty()) {
            table_name = error.table_name;
        }
        diagnostics.push_back({std::move(table_name), error.message, error.page_number});
    }

    const auto complex_column_catalog = read_complex_column_catalog(file, schema);
    for (const auto& error : complex_column_catalog.errors) {
        diagnostics.push_back({error.table_name, error.message, error.page_number});
    }
    for (const auto& association : complex_column_catalog.associations) {
        std::optional<ComplexColumnType> type;
        if (association.type) {
            type = public_complex_column_type(*association.type);
        }
        columns.at(association.conceptual_table_index)
            .at(association.complex_column_index)
            .complex_column_reference = ComplexColumnReference{
            association.conceptual_table_page_number,
            association.complex_type_table_page_number,
            association.complex_type_table_name,
            type,
            association.flat_table_page_number,
            association.flat_table_name,
            association.primary_key_column_name,
            association.foreign_key_column_name,
        };
    }
}

}  // namespace detail

}  // namespace rea_jackcess

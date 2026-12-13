#include "database_internal.hpp"
#include "catalog/row_reader.hpp"
#include "value/attachment_value.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/jet4_table_creator.hpp"
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace rea_jackcess {

Table::Table(std::shared_ptr<detail::TableState> state) : state_(std::move(state)) {}

const std::string& Table::name() const {
    const auto& state = checked_state(state_);
    return state.database->schema.tables[state.schema_index].name;
}

const std::string& Table::object_type() const {
    const auto& state = checked_state(state_);
    return state.database->schema.tables[state.schema_index].object_type;
}

bool Table::is_listed() const {
    const auto& state = checked_state(state_);
    return state.database->schema.tables[state.schema_index].is_listed;
}

bool Table::is_user_table() const {
    const auto& state = checked_state(state_);
    return state.database->schema.tables[state.schema_index].is_user_table;
}

bool Table::is_hidden() const {
    const auto& state = checked_state(state_);
    return state.database->schema.tables[state.schema_index].is_hidden;
}

bool Table::is_linked() const {
    const auto& state = checked_state(state_);
    return state.database->schema.tables[state.schema_index].is_linked;
}

std::uint32_t Table::row_count_header() const {
    const auto& state = checked_state(state_);
    return state.database->schema.tables[state.schema_index].definition.row_count;
}

const std::vector<ColumnInfo>& Table::columns() const {
    const auto& state = checked_state(state_);
    return state.database->columns[state.schema_index];
}

OleStream Table::ole_stream(std::string_view column_name, const Row& row) const {
    const auto& state = checked_state(state_);
    const auto& columns = state.database->columns[state.schema_index];
    const auto found = std::find_if(columns.begin(), columns.end(), [&](const ColumnInfo& column) {
        if (column.name.size() != column_name.size()) {
            return false;
        }
        return std::equal(column.name.begin(), column.name.end(), column_name.begin(),
                          [](char left, char right) {
                              return std::tolower(static_cast<unsigned char>(left)) ==
                                     std::tolower(static_cast<unsigned char>(right));
                          });
    });
    if (found == columns.end()) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Table has no column named " + std::string(column_name),
                            state.database->file.path());
    }
    if (found->type != DataType::ole) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Column " + found->name + " is not an OLE column",
                            state.database->file.path());
    }
    const auto index = static_cast<std::size_t>(found - columns.begin());
    if (index >= row.size()) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Row does not contain column " + found->name,
                            state.database->file.path());
    }
    const auto* blob = std::get_if<BlobValue>(&row.at(index));
    if (blob == nullptr) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Row has no OLE value in column " + found->name,
                            state.database->file.path());
    }
    return OleStream(blob->bytes, found->name);
}

const std::vector<IndexInfo>& Table::indexes() const {
    const auto& table = checked_state(state_);
    return table.database->indexes.at(table.schema_index);
}

void Table::set_error_handler(ErrorHandler handler) {
    const auto& table = checked_state(state_);
    std::lock_guard<std::recursive_mutex> lock(table.database->write_mutex);
    state_->error_handler = std::move(handler);
}

RowId Table::add_row(const std::vector<Value>& values) {
    const auto row_ids = add_rows({values});
    return row_ids.front();
}

std::vector<RowId> Table::add_rows(const std::vector<std::vector<Value>>& rows) {
    const auto& state = checked_state(state_);
    detail::Jet4WriteContext context{state.database->file,
                                     state.database->schema,
                                     state.database->writable,
                                     state.database->write_state_valid,
                                     state.database->write_mutex,
                                     nullptr,
                                     &state.database->columns,
                                     &state.database->column_validators,
                                     &state.database->allow_auto_number_insert};
    return detail::append_jet4_rows(context, state.schema_index, rows);
}

void Table::update_row(RowId row_id, const std::vector<Value>& values) {
    const auto& state = checked_state(state_);
    detail::Jet4WriteContext context{state.database->file,
                                     state.database->schema,
                                     state.database->writable,
                                     state.database->write_state_valid,
                                     state.database->write_mutex,
                                     nullptr,
                                     &state.database->columns,
                                     &state.database->column_validators,
                                     &state.database->allow_auto_number_insert};
    detail::run_jet4_write_operation(context, [&] {
        detail::update_jet4_row(context, state.schema_index, row_id, values);
    });
}

void Table::delete_row(RowId row_id) {
    const auto& state = checked_state(state_);
    detail::Jet4WriteContext context{state.database->file,
                                     state.database->schema,
                                     state.database->writable,
                                     state.database->write_state_valid,
                                     state.database->write_mutex};
    detail::run_jet4_write_operation(context, [&] {
        detail::delete_jet4_row(context, state.schema_index, row_id);
    });
}

void Table::allow_auto_number_insert(bool enabled) {
    const auto& state = checked_state(state_);
    std::lock_guard<std::recursive_mutex> lock(state.database->write_mutex);
    if (state.schema_index >= state.database->allow_auto_number_insert.size()) {
        throw std::out_of_range("Table schema index is outside the database catalog");
    }
    state.database->allow_auto_number_insert[state.schema_index] = enabled;
}

bool Table::allow_auto_number_insert() const {
    const auto& state = checked_state(state_);
    std::lock_guard<std::recursive_mutex> lock(state.database->write_mutex);
    if (state.schema_index >= state.database->allow_auto_number_insert.size()) {
        throw std::out_of_range("Table schema index is outside the database catalog");
    }
    return state.database->allow_auto_number_insert[state.schema_index];
}

void Table::add_index(const IndexBuilder& index) {
    const auto& state = checked_state(state_);
    auto& database = *state.database;
    detail::Jet4WriteContext context{database.file, database.schema, database.writable,
                                     database.write_state_valid, database.write_mutex};
    detail::run_jet4_write_operation(context, [&] {
        auto definition = detail::add_jet4_index(context, state.schema_index, index);
        auto indexes = public_indexes(definition);
        database.indexes[state.schema_index] = std::move(indexes);
        database.schema.tables[state.schema_index].definition = std::move(definition);
    });
}

void Table::add_complex_value(std::string_view column_name, RowId parent_row_id, const Value& value) {
    const auto& state = checked_state(state_);
    auto& database = *state.database;
    detail::Jet4WriteContext context{database.file, database.schema, database.writable,
                                     database.write_state_valid, database.write_mutex};
    context.columns = &database.columns;
    context.column_validators = &database.column_validators;
    context.allow_auto_number_insert = &database.allow_auto_number_insert;
    detail::run_jet4_write_operation(context, [&] {
        detail::add_jet4_complex_value(context, state.schema_index, std::string(column_name),
                                       parent_row_id, value);
    });
}

void Table::add_attachment(std::string_view column_name, RowId parent_row_id, std::string file_name,
                           std::vector<std::uint8_t> file_data) {
    const auto& state = checked_state(state_);
    auto& database = *state.database;
    detail::Jet4WriteContext context{database.file, database.schema, database.writable,
                                     database.write_state_valid, database.write_mutex};
    context.columns = &database.columns;
    context.column_validators = &database.column_validators;
    context.allow_auto_number_insert = &database.allow_auto_number_insert;
    detail::AttachmentPayload attachment{std::move(file_name), std::move(file_data)};
    detail::run_jet4_write_operation(context, [&] {
        detail::add_jet4_complex_value(context, state.schema_index, std::string(column_name),
                                       parent_row_id, Value{}, &attachment);
    });
}

void Table::add_version(std::string_view column_name, RowId parent_row_id, std::string text) {
    const auto& state = checked_state(state_);
    auto& database = *state.database;
    detail::Jet4WriteContext context{database.file, database.schema, database.writable,
                                     database.write_state_valid, database.write_mutex};
    context.columns = &database.columns;
    context.column_validators = &database.column_validators;
    context.allow_auto_number_insert = &database.allow_auto_number_insert;
    detail::run_jet4_write_operation(context, [&] {
        detail::add_jet4_complex_version(context, state.schema_index, std::string(column_name),
                                         parent_row_id, text);
    });
}

void Table::add_column(const ColumnBuilder& column) {
    const auto& state = checked_state(state_);
    auto& database = *state.database;
    detail::Jet4WriteContext context{database.file, database.schema, database.writable,
                                     database.write_state_valid, database.write_mutex};
    detail::run_jet4_write_operation(context, [&] {
        auto definition = detail::add_jet4_column(context, state.schema_index, column);
        auto columns = public_columns(definition);
        database.columns[state.schema_index] = std::move(columns);
        database.schema.tables[state.schema_index].definition = std::move(definition);
    });
}

}  // namespace rea_jackcess

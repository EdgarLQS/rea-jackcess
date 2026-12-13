#include "database_internal.hpp"
#include "format/jet_format.hpp"
#include "catalog/property_map.hpp"
#include "catalog/system_catalog.hpp"
#include "catalog/row_reader.hpp"
#include "write/jet4_row_writer.hpp"
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace rea_jackcess {

namespace {

std::vector<PropertyMapInfo> object_property_maps(const detail::PageFile& file,
                                                  const std::string& name,
                                                  std::int16_t type,
                                                  std::optional<std::uint64_t> id) {
    if (!detail::has_jet4_page_layout(file.format().version)) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Property maps are currently supported only for Jet4 and ACE databases",
                            file.path());
    }
    const auto catalog = detail::read_table_definition(file, 2);
    const auto objects = detail::read_system_catalog_objects(file, catalog, name);
    for (const auto& object : objects) {
        if (object.name != name || object.type != type ||
            (id && (!object.id || *object.id < 0 || static_cast<std::uint64_t>(*object.id) != *id))) {
            continue;
        }
        if (object.property_error) {
            DatabaseErrorContext context;
            context.table_name = name;
            context.row_number = object.row_number;
            context.column_name = "LvProp";
            throw DatabaseError(DatabaseErrorCode::corrupted_file, *object.property_error, file.path(),
                                object.property_error_page, std::move(context));
        }
        if (object.property_bytes) {
            auto maps = detail::read_property_maps(file, name, object.page_number, object.row_number,
                                                   *object.property_bytes);
            detail::decode_property_values(file, name, object.page_number, object.row_number, maps);
            return maps;
        }
        return {};
    }
    return {};
}

}

std::vector<PropertyMapInfo> Table::property_maps() const {
    const auto& state = checked_state(state_);
    const auto& table = state.database->schema.tables.at(state.schema_index);
    return object_property_maps(state.database->file, table.name, 1, table.definition_page_number);
}

std::vector<PropertyMapInfo> Database::property_maps() const {
    return object_property_maps(checked_state(state_).file, "MSysDb", 2, std::nullopt);
}

namespace {

void save_object_property_maps(detail::DatabaseState& state, const std::string& name,
                               std::int16_t type, std::optional<std::uint64_t> id,
                               const std::vector<std::uint8_t>& bytes) {
    if (!state.writable) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Saving property maps requires a writable Jet4 or ACE database",
                            state.file.path());
    }
    const auto& tables = state.schema.tables;
    const auto catalog = std::find_if(tables.begin(), tables.end(), [](const auto& table) {
        return table.definition_page_number == 2 && !table.is_user_table;
    });
    if (catalog == tables.end()) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "The MSysObjects catalog is unavailable", state.file.path());
    }
    const auto objects = detail::read_system_catalog_objects(state.file, catalog->definition, name);
    const auto object = std::find_if(objects.begin(), objects.end(), [&](const auto& item) {
        return item.name == name && item.type == type &&
               (!id || (item.id && *item.id >= 0 && static_cast<std::uint64_t>(*item.id) == *id));
    });
    if (object == objects.end() || !object->property_column_present) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Object property storage is unavailable", state.file.path());
    }
    detail::Jet4WriteContext context{state.file, state.schema, state.writable,
                                     state.write_state_valid, state.write_mutex};
    detail::update_jet4_catalog_properties(context, static_cast<std::size_t>(catalog - tables.begin()),
                                          {object->page_number, object->row_number}, bytes);
}

}

void Database::save_property_maps(const std::vector<PropertyMapInfo>& maps) {
    if (!state_) {
        throw std::logic_error("Database has no state; it may have been moved from");
    }
    std::lock_guard<std::recursive_mutex> lock(state_->write_mutex);
    save_object_property_maps(*state_, "MSysDb", 2, std::nullopt, detail::encode_property_maps(maps));
}

void Database::set_column_validator_factory(ColumnValidatorFactory factory) {
    if (!state_) {
        throw std::logic_error("Database has no state; it may have been moved from");
    }
    std::lock_guard<std::recursive_mutex> lock(state_->write_mutex);
    std::vector<std::vector<ColumnValidator>> validators;
    validators.reserve(state_->schema.tables.size());
    for (std::size_t table_index = 0; table_index < state_->schema.tables.size(); ++table_index) {
        const auto& table = state_->schema.tables[table_index];
        std::vector<ColumnValidator> table_validators;
        table_validators.reserve(state_->columns[table_index].size());
        for (const auto& column : state_->columns[table_index]) {
            table_validators.push_back(factory ? factory(table.name, column) : ColumnValidator{});
        }
        validators.push_back(std::move(table_validators));
    }
    state_->column_validators = std::move(validators);
}

void Database::set_error_handler(ErrorHandler handler) {
    if (!state_) {
        throw std::logic_error("Database has no state; it may have been moved from");
    }
    std::lock_guard<std::recursive_mutex> lock(state_->write_mutex);
    state_->error_handler = std::move(handler);
}

void Table::save_property_maps(const std::vector<PropertyMapInfo>& maps) {
    const auto& state = checked_state(state_);
    auto& database = *state.database;
    std::lock_guard<std::recursive_mutex> lock(database.write_mutex);
    auto& table = database.schema.tables.at(state.schema_index);
    if (!database.writable || !table.is_user_table || table.is_linked) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Saving table properties requires a writable local user table", database.file.path());
    }

    const auto bytes = detail::encode_property_maps(maps);
    std::vector<std::string> names;
    names.reserve(table.definition.columns.size());
    for (const auto& column : table.definition.columns) {
        names.push_back(column.name);
    }
    const auto nullable = detail::read_column_nullability(database.file, table.name,
                                                           table.definition_page_number, 0, names, bytes);
    const auto property = [&](std::string_view name) {
        return detail::read_column_text_properties(database.file, table.name,
                                                   table.definition_page_number, 0, names, bytes, name);
    };
    auto defaults = property("DefaultValue");
    auto rules = property("ValidationRule");
    auto messages = property("ValidationText");
    auto expressions = property("Expression");
    const auto table_validation_rule = detail::read_text_property(
        database.file, table.name, table.definition_page_number, 0, bytes, "ValidationRule");
    const auto table_validation_text = detail::read_text_property(
        database.file, table.name, table.definition_page_number, 0, bytes, "ValidationText");
    save_object_property_maps(database, table.name, 1, table.definition_page_number, bytes);
    for (std::size_t i = 0; i < nullable.size(); ++i) {
        table.definition.columns[i].nullable = nullable[i];
        table.definition.columns[i].default_expression = std::move(defaults[i]);
        table.definition.columns[i].validation_rule = std::move(rules[i]);
        table.definition.columns[i].validation_text = std::move(messages[i]);
        if (table.definition.columns[i].calculated) {
            table.definition.columns[i].calculated_expression = std::move(expressions[i]);
        }
        database.columns[state.schema_index][i].nullable = nullable[i];
    }
    table.definition.table_validation_rule = table_validation_rule;
    table.definition.table_validation_text = table_validation_text;
    table.definition.column_properties_available = true;
}

}  // namespace rea_jackcess

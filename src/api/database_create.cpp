#include "database_internal.hpp"
#include "page/write_journal.hpp"
#include "format/jet_format.hpp"
#include "catalog/system_catalog.hpp"
#include "write/jet4_database_creator.hpp"
#include "write/jet4_relationship_creator.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/jet4_table_creator.hpp"
#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace rea_jackcess {

using detail::public_data_type;

namespace {

// Reloads a table definition that a write operation changed on disk. Column property fields keep
// the in-memory values, since they are not part of the page definition itself.
void refresh_cached_definition(detail::DatabaseState& state, std::size_t position) {
    auto& table = state.schema.tables.at(position);
    auto updated = detail::read_table_definition(state.file, table.definition_page_number);
    const auto count = std::min(updated.columns.size(), table.definition.columns.size());
    for (std::size_t column = 0; column < count; ++column) {
        const auto& previous = table.definition.columns[column];
        updated.columns[column].nullable = previous.nullable;
        updated.columns[column].default_expression = previous.default_expression;
        updated.columns[column].validation_rule = previous.validation_rule;
        updated.columns[column].validation_text = previous.validation_text;
    }
    updated.column_properties_available = table.definition.column_properties_available;
    state.indexes[position] = public_indexes(updated);
    table.definition = std::move(updated);
}

std::optional<std::size_t> system_catalog_position(const detail::DatabaseState& state) {
    for (std::size_t position = 0; position < state.schema.tables.size(); ++position) {
        const auto& table = state.schema.tables[position];
        if (table.definition_page_number == 2 && !table.is_user_table) {
            return position;
        }
    }
    return std::nullopt;
}

}

void Database::create_relationship(const RelationshipBuilder& relationship) {
    if (!state_) {
        throw std::logic_error("Database has no state; it may have been moved from");
    }
    std::lock_guard<std::recursive_mutex> lock(state_->write_mutex);
    detail::Jet4WriteContext context{state_->file,
                                     state_->schema,
                                     state_->writable,
                                     state_->write_state_valid,
                                     state_->write_mutex};
    detail::RelationshipDefinition definition;
    if (context.writable && context.write_state_valid) {
        definition.name = detail::prepare_relationship_name(*this, relationship);
    }
    definition.from_table = relationship.from_table();
    definition.to_table = relationship.to_table();
    definition.referential_integrity = relationship.referential_integrity();
    definition.cascade_updates = relationship.cascade_updates();
    definition.cascade_deletes = relationship.cascade_deletes();
    definition.cascade_null_on_delete = relationship.cascade_null_on_delete();
    definition.join_type = relationship.join_type();
    definition.columns.reserve(relationship.columns().size());
    for (const auto& column : relationship.columns()) {
        definition.columns.emplace_back(column.from_column, column.to_column);
    }
    std::vector<std::size_t> changed_tables;
    detail::run_jet4_write_operation(context, [&] {
        changed_tables = detail::create_jet4_relationship(context, definition);
    });
    for (const auto position : changed_tables) {
        refresh_cached_definition(*state_, position);
    }
    if (const auto catalog = system_catalog_position(*state_)) {
        refresh_cached_definition(*state_, *catalog);
    }
}

Database Database::create(const std::filesystem::path& path, DatabaseFormat format) {
    return create(path, format, {});
}

Database Database::create(const std::filesystem::path& path,
                           DatabaseFormat format,
                           const std::vector<TableBuilder>& tables) {
    // ACE formats seed an .accdb template and use the matching engine version for each table.
    const auto engine_for = [](DatabaseFormat requested) {
        switch (requested) {
            case DatabaseFormat::v2007: return EngineVersion::ace2007;
            case DatabaseFormat::v2010: return EngineVersion::ace2010;
            case DatabaseFormat::v2016: return EngineVersion::ace2016;
            case DatabaseFormat::v2019: return EngineVersion::ace2019;
            default: return EngineVersion::jet4;
        }
    };
    const EngineVersion engine = engine_for(format);

    if (detail::WriteJournal::pending(path)) {
        // The destination is replaced wholesale, so pre-images recorded for the old file must not
        // be replayed into the new one.
        std::error_code ignored;
        std::filesystem::remove(detail::WriteJournal::path_for(path), ignored);
    }

    std::optional<detail::PageFileWriteLock> replacement_lock;
    std::error_code existence_error;
    if (std::filesystem::exists(path, existence_error)) {
        replacement_lock.emplace(detail::PageFileWriteLock::acquire_for_replacement(path));
    } else if (existence_error) {
        throw DatabaseError(DatabaseErrorCode::io_error,
                            "Cannot determine whether the database destination exists: " +
                                existence_error.message(),
                            path);
    }

    auto staged = detail::stage_jet4_database(path, format);
    for (const auto& table : tables) {
        detail::create_jet4_table(staged.temporary_path(), engine, table);
    }

    {
        auto validation_database = Database::open(staged.temporary_path());
        const auto created_tables = validation_database.tables();
        for (const auto& expected : tables) {
            const auto created = std::find_if(created_tables.begin(), created_tables.end(), [&](const Table& candidate) {
                return candidate.name() == expected.name();
            });
            if (created == created_tables.end() || !created->is_user_table() ||
                created->columns().size() != expected.columns().size()) {
                throw DatabaseError(DatabaseErrorCode::corrupted_file,
                                    "Staged database does not contain the requested table schema",
                                    staged.temporary_path());
            }
            for (std::size_t index = 0; index < expected.columns().size(); ++index) {
                if (created->columns()[index].name != expected.columns()[index].name() ||
                    created->columns()[index].type != expected.columns()[index].type()) {
                    throw DatabaseError(DatabaseErrorCode::corrupted_file,
                                        "Staged database table columns do not match the requested schema",
                                        staged.temporary_path());
                }
            }
            const auto& indexes = created->indexes();
            if (!std::equal(indexes.begin(), indexes.end(),
                            expected.indexes().begin(), expected.indexes().end(),
                            [](const IndexInfo& actual, const IndexBuilder& requested) {
                                return actual.name == requested.name() &&
                                       actual.unique == requested.unique() &&
                                       actual.primary_key == requested.primary_key() &&
                                       actual.required == requested.required() &&
                                       actual.ignore_nulls == requested.ignore_nulls() &&
                                       std::equal(actual.columns.begin(), actual.columns.end(),
                                                  requested.columns().begin(), requested.columns().end(),
                                                  [](const IndexColumnInfo& actual_column,
                                                     const IndexColumnBuilder& requested_column) {
                                                      return actual_column.name == requested_column.name &&
                                                             actual_column.ascending == requested_column.ascending;
                                                  });
                            })) {
                throw DatabaseError(DatabaseErrorCode::corrupted_file,
                                    "Staged database indexes do not match the requested schema",
                                    staged.temporary_path());
            }
            if (created->rows().next()) {
                throw DatabaseError(DatabaseErrorCode::corrupted_file,
                                    "Newly created table unexpectedly contains rows",
                                    staged.temporary_path());
            }
        }
    }
    staged.publish();
    return Database::open(path);
}

Table Database::create_table(const TableBuilder& builder) {
    if (!state_) {
        throw std::logic_error("Database has no state; it may have been moved from");
    }
    const auto& file = state_->file;
    const auto reject = [&](const char* message) {
        return DatabaseError(DatabaseErrorCode::unsupported_operation, message, file.path());
    };
    if (!state_->writable) {
        throw reject("Creating a table requires a read-write database handle");
    }
    if (!detail::has_jet4_page_layout(file.format().version) || file.format().page_size != 4096) {
        throw reject("Creating a table in an existing database currently requires a Jet4 or ACE 4 KB page database");
    }
    if (!state_->write_state_valid) {
        throw DatabaseError(DatabaseErrorCode::io_error,
                            "A previous write left the database in an unknown state; reopen it before creating a table",
                            file.path());
    }

    detail::Jet4WriteContext context{state_->file, state_->schema, state_->writable,
                                     state_->write_state_valid, state_->write_mutex};
    std::size_t new_schema_index = 0;
    detail::run_jet4_write_operation(context, [&] {
        const std::uint64_t definition_page = state_->file.page_count();
        detail::create_jet4_table(state_->file.path(), state_->file.format().version, builder,
                                  context.undo);
        // Reopen the file so the in-memory page accessor sees the pages the writer appended.
        state_->file = detail::PageFile::open(state_->file.path());
        auto definition = detail::read_table_definition(state_->file, definition_page);
        detail::ReadableTableSchema schema;
        schema.name = builder.name();
        schema.definition_page_number = definition_page;
        schema.object_type = "Table";
        schema.is_user_table = true;
        schema.is_listed = true;
        schema.is_linked = false;
        schema.is_hidden = false;
        schema.definition = std::move(definition);
        std::vector<ColumnInfo> table_columns;
        table_columns.reserve(schema.definition.columns.size());
        for (const auto& column : schema.definition.columns) {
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
        new_schema_index = state_->schema.tables.size();
        state_->schema.tables.push_back(std::move(schema));
        state_->columns.push_back(std::move(table_columns));
        state_->column_validators.emplace_back(state_->schema.tables.back().definition.columns.size());
        state_->allow_auto_number_insert.push_back(false);
        state_->indexes.push_back(public_indexes(state_->schema.tables.back().definition));
    });
    if (const auto catalog = system_catalog_position(*state_)) {
        refresh_cached_definition(*state_, *catalog);
    }

    auto table_state = std::make_shared<detail::TableState>();
    table_state->database = state_;
    table_state->schema_index = new_schema_index;
    return Table(std::move(table_state));
}

}  // namespace rea_jackcess

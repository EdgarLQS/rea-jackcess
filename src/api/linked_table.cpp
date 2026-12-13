#include "database_internal.hpp"
#include "catalog/row_reader.hpp"
#include "value/value_decode.hpp"
#include "catalog/system_catalog.hpp"
#include "write/jet4_row_writer.hpp"
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace rea_jackcess {

std::vector<LinkedTableInfo> Database::linked_tables() const {
    const auto& file = checked_state(state_).file;
    const auto catalog = detail::read_table_definition(file, 2);
    auto objects = detail::read_system_catalog_objects(file, catalog, std::string_view{}, true);
    std::vector<LinkedTableInfo> links;
    for (auto& object : objects) {
        if (object.name && (object.type == 4 || object.type == 6)) {
            links.push_back({std::move(*object.name),
                             object.type == 4 ? LinkedTableKind::odbc : LinkedTableKind::file,
                             std::move(object.linked_database), std::move(object.linked_table),
                             std::move(object.connection_string)});
        }
    }
    return links;
}

void Database::create_linked_table(std::string name, std::string target_database, std::string target_table) {
    if (!state_) {
        throw std::logic_error("Database has no state; it may have been moved from");
    }
    std::lock_guard<std::recursive_mutex> lock(state_->write_mutex);
    const auto& file = state_->file;
    const auto reject = [&](const char* message) {
        return DatabaseError(DatabaseErrorCode::unsupported_operation, message, file.path());
    };
    if (!state_->writable || file.format().version != EngineVersion::jet4) {
        throw reject("Creating a link requires a writable Jet4 database");
    }
    if (name.empty() || target_database.empty() || target_table.empty()) {
        throw std::invalid_argument("Link name, database and target table are required");
    }

    const auto& tables = state_->schema.tables;
    const auto catalog = std::find_if(tables.begin(), tables.end(), [](const auto& table) {
        return table.definition_page_number == 2 && !table.is_user_table;
    });
    if (catalog == tables.end()) {
        throw reject("The MSysObjects catalog is unavailable");
    }
    const auto objects = detail::read_system_catalog_objects(file, catalog->definition, std::string_view{});
    const auto container = std::find_if(objects.begin(), objects.end(), [](const auto& object) {
        return object.name == "Tables" && object.type == 3 && object.id;
    });
    if (container == objects.end()) {
        throw reject("The system catalog has no Tables container");
    }
    const auto fold = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; };
    auto max_id = std::numeric_limits<std::int32_t>::min();
    for (const auto& object : objects) {
        if (object.id && *object.id < 0) {
            max_id = std::max(max_id, *object.id);
        }
        if (object.parent_id == container->id && object.name &&
            std::equal(name.begin(), name.end(), object.name->begin(), object.name->end(),
                       [&](char lhs, char rhs) { return fold(lhs) == fold(rhs); })) {
            throw reject("A catalog object with that table name already exists");
        }
    }
    if (max_id == -1) {
        throw reject("There are no remaining synthetic table identifiers");
    }
    const auto column_for = [&](const detail::TableDefinition& definition,
                                std::string_view field) -> const detail::ColumnDefinition& {
        const auto column = std::find_if(definition.columns.begin(), definition.columns.end(),
                                         [&](const auto& item) { return item.name == field; });
        if (column == definition.columns.end()) {
            throw reject("The system catalog is missing a link metadata field");
        }
        return *column;
    };
    const auto access = std::find_if(tables.begin(), tables.end(), [](const auto& table) {
        return table.name == "MSysACEs" && !table.is_user_table;
    });
    if (access == tables.end()) {
        throw reject("The MSysACEs catalog is unavailable");
    }
    const auto& access_id = column_for(access->definition, "ObjectId");
    const auto& access_sid = column_for(access->definition, "SID");
    const auto& access_mask = column_for(access->definition, "ACM");
    const auto& access_inherit = column_for(access->definition, "FInheritable");
    const auto object_id = max_id + 1;
    const BlobValue default_sid{{0xa6, 0x33}};
    std::vector<std::vector<Value>> access_rows;
    const auto add_access = [&](BlobValue sid) {
        std::vector<Value> values(access->definition.columns.size());
        values.at(access_id.column_number) = object_id;
        values.at(access_sid.column_number) = std::move(sid);
        values.at(access_mask.column_number) = std::int32_t{1048575};
        values.at(access_inherit.column_number) = false;
        access_rows.push_back(std::move(values));
    };
    detail::TableRowReader reader(file, access->name, access->definition);
    while (const auto row = reader.next()) {
        const auto id = detail::decode_jet4_value(file, access->name, *row, access_id);
        const auto* number = std::get_if<std::int32_t>(&id);
        if (!number || *number != *container->id) {
            continue;
        }
        auto sid = detail::decode_jet4_value(file, access->name, *row, access_sid);
        const auto* bytes = std::get_if<BlobValue>(&sid);
        if (!bytes) {
            throw reject("A Tables access control entry has no SID");
        }
        add_access(*bytes);
    }
    if (access_rows.empty()) {
        add_access(default_sid);
    }

    std::vector<Value> row(catalog->definition.columns.size());
    const auto set = [&](std::string_view field, Value value) {
        row.at(column_for(catalog->definition, field).column_number) = std::move(value);
    };
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto date_serial = 25569.0 + std::chrono::duration<double>(now).count() / 86400.0;
    set("Id", object_id);
    set("ParentId", *container->id);
    set("Name", std::move(name));
    set("Type", std::int16_t{6});
    set("Flags", std::int32_t{0});
    set("DateCreate", date_serial);
    set("DateUpdate", date_serial);
    set("Owner", default_sid);
    set("Database", MemoValue{std::move(target_database), {}});
    set("ForeignName", std::move(target_table));

    detail::Jet4WriteContext context{state_->file, state_->schema, state_->writable,
                                     state_->write_state_valid, state_->write_mutex};
    detail::run_jet4_write_operation(context, [&] {
        detail::append_jet4_catalog_rows(context, static_cast<std::size_t>(catalog - tables.begin()), {row});
        detail::append_jet4_catalog_rows(context, static_cast<std::size_t>(access - tables.begin()), access_rows);
    });
}

}  // namespace rea_jackcess

#include "catalog/row_reader.hpp"
#include "catalog/table_definition.hpp"
#include "index/index_cursor.hpp"
#include "page/page_writer.hpp"
#include "util/little_endian.hpp"
#include "value/jet4_value.hpp"
#include "write/constraint/foreign_keys.hpp"
#include "write/constraint/validation.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/row/errors.hpp"
#include "write/row/table_layout.hpp"
#include "write/row/update.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace rea_jackcess::detail {

void add_jet4_complex_item(Jet4WriteContext& context, std::size_t table_index,
                           const std::string& column_name, RowId parent_row_id, const Value& value,
                           const AttachmentPayload* attachment, const std::string* version_text);

// Adds one multi-value/attachment item to a parent row's complex column. The parent cell stores a
// foreign key; a new key is assigned (max flat key + 1) when the cell is empty. A flat-table row
// [fk, pk, value] is appended and the parent row's key is written back in the same batch.
void add_jet4_complex_value(Jet4WriteContext& context,
                            std::size_t table_index,
                            const std::string& column_name,
                            RowId parent_row_id,
                            const Value& value,
                            const AttachmentPayload* attachment) {
    add_jet4_complex_item(context, table_index, column_name, parent_row_id, value, attachment, nullptr);
}

void add_jet4_complex_version(Jet4WriteContext& context, std::size_t table_index,
                              const std::string& column_name, RowId parent_row_id,
                              const std::string& text) {
    add_jet4_complex_item(context, table_index, column_name, parent_row_id, Value{}, nullptr, &text);
}

static Value current_local_datetime() {
    const auto now = std::chrono::system_clock::now();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    const std::time_t local = static_cast<std::time_t>(seconds);
    std::tm broken{};
    localtime_r(&local, &broken);
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M", &broken);
    return DateTimeValue{std::string(buffer)};
}

void add_jet4_complex_item(Jet4WriteContext& context, std::size_t table_index,
                           const std::string& column_name, RowId parent_row_id, const Value& value,
                           const AttachmentPayload* attachment, const std::string* version_text) {
    const auto& parent_table = context.schema.tables.at(table_index);
    if (!context.writable) {
        unsupported_table_write(context.file, parent_table.name,
                                "Complex value creation requires a writable database");
    }
    std::lock_guard<std::recursive_mutex> write_lock(context.write_mutex);
    if (!context.write_state_valid) {
        throw_table_error(DatabaseErrorCode::io_error, context.file, parent_table.name,
                          "Database write state is invalid after a previous write failure");
    }
    const auto file = PageFile::open(context.file.path());
    if (file.page_count() != context.file.page_count()) {
        throw_table_error(DatabaseErrorCode::io_error, file, parent_table.name,
                          "Database file size changed outside this writable handle");
    }
    const auto& parent_columns = context.columns->at(table_index);
    const auto parent_column = std::find_if(parent_table.definition.columns.begin(),
                                            parent_table.definition.columns.end(),
                                            [&](const auto& candidate) {
        return ascii_equal_ignore_case(candidate.name, column_name);
    });
    if (parent_column == parent_table.definition.columns.end() || parent_column->type != 0x12) {
        unsupported_table_write(file, parent_table.name, "Named column is not a complex column");
    }
    const auto& reference = parent_columns.at(parent_column->column_number).complex_column_reference;
    const bool is_attachment = attachment != nullptr;
    const bool is_version = version_text != nullptr;
    const auto expected_type = is_attachment ? ComplexColumnType::attachment
                              : is_version  ? ComplexColumnType::version_history
                                            : ComplexColumnType::multi_value;
    if (!reference || reference->type != expected_type || !reference->flat_table_name ||
        !reference->primary_key_column_name || !reference->foreign_key_column_name) {
        unsupported_table_write(file, parent_table.name,
                                is_attachment ? "Attachment creation requires a resolved attachment column"
                                : is_version   ? "Version creation requires a resolved version-history column"
                                               : "Multi-value creation requires a resolved multi-value column");
    }
    const auto flat_position = std::find_if(context.schema.tables.begin(), context.schema.tables.end(),
                                            [&](const auto& table) {
        return table.definition_page_number == reference->flat_table_page_number;
    });
    if (flat_position == context.schema.tables.end()) {
        throw_table_error(DatabaseErrorCode::corrupted_file, file, parent_table.name,
                          "Complex column references an unknown flat table");
    }
    const auto flat_index = static_cast<std::size_t>(flat_position - context.schema.tables.begin());
    const auto& flat_table = *flat_position;
    const auto flat_fk = std::find_if(flat_table.definition.columns.begin(),
                                      flat_table.definition.columns.end(), [&](const auto& candidate) {
        return ascii_equal_ignore_case(candidate.name, *reference->foreign_key_column_name);
    });
    const auto flat_pk = std::find_if(flat_table.definition.columns.begin(),
                                      flat_table.definition.columns.end(), [&](const auto& candidate) {
        return ascii_equal_ignore_case(candidate.name, *reference->primary_key_column_name);
    });
    if (flat_fk == flat_table.definition.columns.end() || flat_pk == flat_table.definition.columns.end()) {
        throw_table_error(DatabaseErrorCode::corrupted_file, file, parent_table.name,
                          "Complex flat table is missing its key columns");
    }

    // Determine the foreign key: an existing one from the parent row, else one past the flat
    // table's largest key.
    const TableDefinition parent_definition = read_current_table_definition(file, parent_table);
    TableRowReader parent_reader(file, parent_table.name, parent_definition);
    const auto old_row = parent_reader.read_at(parent_row_id.page_number, parent_row_id.row_number);
    const auto old_values = decode_row_values(file, parent_table, parent_definition, old_row);
    const auto existing_key = decode_jet4_complex_value_foreign_key(file, parent_table.name, old_row,
                                                                    *parent_column);
    std::int32_t foreign_key = 0;
    if (existing_key) {
        foreign_key = *existing_key;
    } else {
        const auto flat_rows = read_table_rows(file, flat_table.name, flat_table.definition);
        std::int32_t maximum = 0;
        for (const auto& row : flat_rows) {
            const auto key_value = decode_jet4_value(file, flat_table.name, row, *flat_fk);
            if (const auto* key = std::get_if<std::int32_t>(&key_value)) {
                maximum = std::max(maximum, *key);
            }
        }
        if (maximum == std::numeric_limits<std::int32_t>::max()) {
            unsupported_table_write(file, parent_table.name, "Complex flat table key space is exhausted");
        }
        foreign_key = maximum + 1;
    }

    // Append the flat row first so a parent key write failure leaves no dangling reference.
    std::vector<Value> flat_row(flat_table.definition.columns.size(), std::monostate{});
    flat_row[static_cast<std::size_t>(flat_fk - flat_table.definition.columns.begin())] = foreign_key;
    // The catalog append path does not run AutoNumber assignment, so supply the primary key
    // explicitly: one past the largest existing key (also past the header counter, which may lag).
    if ((flat_pk->flags & 0x04) != 0) {
        const auto flat_header = file.read_page(flat_table.definition_page_number);
        std::int32_t next_key = static_cast<std::int32_t>(read_u32(flat_header, next_auto_number_offset));
        for (const auto& row : read_table_rows(file, flat_table.name, flat_table.definition)) {
            const auto key_value = decode_jet4_value(file, flat_table.name, row, *flat_pk);
            if (const auto* key = std::get_if<std::int32_t>(&key_value)) {
                next_key = std::max(next_key, *key);
            }
        }
        if (next_key == std::numeric_limits<std::int32_t>::max()) {
            unsupported_table_write(file, parent_table.name, "Complex flat table AutoNumber is exhausted");
        }
        flat_row[static_cast<std::size_t>(flat_pk - flat_table.definition.columns.begin())] = next_key + 1;
    }
    const auto flat_pk_position = static_cast<std::size_t>(flat_pk - flat_table.definition.columns.begin());
    const auto flat_fk_position = static_cast<std::size_t>(flat_fk - flat_table.definition.columns.begin());
    if (is_attachment) {
        // Attachment columns: FileData (OLE wrapper), FileName, FileType, FileTimeStamp, FileURL,
        // FileFlags. Column roles follow the same name/type rules as the reader.
        const auto column_position = [&](std::string_view name) -> std::optional<std::size_t> {
            for (std::size_t i = 0; i < flat_table.definition.columns.size(); ++i) {
                if (ascii_equal_ignore_case(flat_table.definition.columns[i].name, name)) {
                    return i;
                }
            }
            return std::nullopt;
        };
        const auto data_pos = column_position("FileData");
        const auto name_pos = column_position("FileName");
        const auto type_pos = column_position("FileType");
        const auto time_pos = column_position("FileTimeStamp");
        if (!data_pos || !name_pos) {
            unsupported_table_write(file, parent_table.name,
                                    "Attachment flat table is missing its FileData or FileName column");
        }
        // OLE wrapper: 4-byte type 0 (raw), 4-byte length, then [4-byte content header length][file].
        std::vector<std::uint8_t> wrapped(8, 0);
        const auto inner_size = static_cast<std::uint32_t>(attachment->data.size());
        std::vector<std::uint8_t> inner{4, 0, 0, 0};  // content header length = 4
        inner.insert(inner.end(), attachment->data.begin(), attachment->data.end());
        write_u32(wrapped, 0, 0);
        write_u32(wrapped, 4, static_cast<std::uint32_t>(inner.size()));
        wrapped.insert(wrapped.end(), inner.begin(), inner.end());
        flat_row[*data_pos] = BlobValue{std::move(wrapped)};
        flat_row[*name_pos] = attachment->file_name;
        if (type_pos) {
            const auto dot = attachment->file_name.rfind('.');
            flat_row[*type_pos] = dot == std::string::npos ? std::string{}
                                                           : attachment->file_name.substr(dot + 1);
        }
        if (time_pos) {
            flat_row[*time_pos] = current_local_datetime();
        }
    } else if (is_version) {
        // Version history: a MEMO column holds the text and a SHORT_DATE_TIME column the time.
        std::optional<std::size_t> value_pos;
        std::optional<std::size_t> modified_pos;
        for (std::size_t i = 0; i < flat_table.definition.columns.size(); ++i) {
            if (i == flat_pk_position || i == flat_fk_position) {
                continue;
            }
            const auto type = flat_table.definition.columns[i].type;
            if (!value_pos && type == 0x0c) {
                value_pos = i;
            } else if (!modified_pos && type == 0x08) {
                modified_pos = i;
            }
        }
        if (!value_pos) {
            unsupported_table_write(file, parent_table.name,
                                    "Version-history flat table is missing its MEMO value column");
        }
        flat_row[*value_pos] = MemoValue{*version_text, {}};
        if (modified_pos) {
            flat_row[*modified_pos] = current_local_datetime();
        }
    } else {
        // The scalar item lives in the flat table's value column: the one column that is neither
        // the foreign key, the AutoNumber primary key, nor a key column of the composite index.
        const auto value_position = [&]() -> std::optional<std::size_t> {
            for (std::size_t i = 0; i < flat_table.definition.columns.size(); ++i) {
                if (i == flat_pk_position || i == flat_fk_position) {
                    continue;
                }
                const auto& candidate = flat_table.definition.columns[i];
                if (candidate.type == 0x0a || candidate.type == 0x0c) {
                    return i;
                }
            }
            return std::nullopt;
        }();
        if (!value_position) {
            unsupported_table_write(file, parent_table.name,
                                    "Complex flat table has no TEXT value column for the item");
        }
        flat_row[*value_position] = value;
    }
    // The primary key column is an AutoNumber; leaving it NULL lets append assign the next value.
    // The flat table is a hidden (f_ prefixed) table; append through the catalog path that permits
    // non-user tables.
    append_jet4_catalog_rows(context, flat_index, {flat_row});

    if (!existing_key) {
        auto updated_values = old_values;
        updated_values[parent_column->column_number] = foreign_key;
        CascadeSeed seed;
        update_jet4_row_impl(context, table_index, parent_row_id, updated_values, seed, nullptr, true);
    }
}

}  // namespace rea_jackcess::detail

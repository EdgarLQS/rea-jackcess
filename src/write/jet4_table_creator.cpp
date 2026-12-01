#include "jet4_table_creator.hpp"
#include "jet4_fixed_type.hpp"
#include "jet4_global_usage_map.hpp"
#include "jet4_index_entry.hpp"
#include "jet4_variable_type.hpp"

#include "../format/jet_format.hpp"
#include "../util/little_endian.hpp"
#include "../catalog/row_reader.hpp"
#include "../catalog/system_catalog.hpp"
#include "../catalog/table_definition.hpp"
#include "../catalog/usage_map.hpp"
#include "../page/data_page.hpp"
#include "../page/page_file.hpp"
#include "../page/page_types.hpp"
#include "../page/page_writer.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rea_jackcess::detail {
namespace {

constexpr std::uint64_t table_definition_header_size = 63;
constexpr std::uint64_t column_definition_size = 25;
constexpr std::uint64_t table_definition_trailer_size = 2;
constexpr std::uint64_t data_page_table_definition_offset = 4;
constexpr std::uint64_t data_page_row_count_offset = 12;
constexpr std::uint64_t data_page_row_directory_offset = 14;
constexpr std::uint64_t index_table_definition_offset = 4;
constexpr std::uint64_t index_entry_mask_offset = 27;
constexpr std::uint64_t index_entry_mask_size = 453;
constexpr std::uint64_t index_entry_data_offset = index_entry_mask_offset + index_entry_mask_size;
constexpr std::uint32_t table_definition_magic = 0x659;
constexpr std::uint32_t physical_index_magic = 1923;
constexpr std::uint64_t physical_index_block_size = 52;
constexpr std::uint64_t logical_index_block_size = 28;
constexpr std::uint64_t index_row_count_block_size = 12;
constexpr std::uint32_t maximum_indexes_per_table = 32;
constexpr std::uint16_t maximum_index_columns = 10;
constexpr std::uint16_t unused_index_column = 0xffff;
constexpr std::uint8_t primary_index_type = 0x01;
constexpr std::uint8_t ascending_index_column_flag = 0x01;
constexpr std::uint8_t user_table_type = 0x4e;
constexpr std::uint8_t short_type = jet4_short_type_code;
constexpr std::uint8_t long_type = jet4_long_type_code;
constexpr std::uint8_t date_type = 0x08;
constexpr std::uint8_t text_type = 0x0a;
constexpr std::uint8_t binary_type = 0x09;
constexpr std::int16_t table_object_type = 1;
constexpr std::int16_t database_properties_object_type = 2;
constexpr std::int16_t directory_object_type = 3;

[[noreturn]] void unsupported_operation(const std::filesystem::path& path, const char* message) {
    throw DatabaseError(DatabaseErrorCode::unsupported_operation, message, path);
}

[[noreturn]] void corrupted_file(const std::filesystem::path& path,
                                 std::uint64_t page_number,
                                 const char* message) {
    throw DatabaseError(DatabaseErrorCode::corrupted_file, message, path, page_number);
}

void write_u24_le(std::vector<std::uint8_t>& bytes, std::uint64_t offset, std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xff);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xff);
    bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xff);
}

void append_u16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xff));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xff));
}

void append_u32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xff));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xff));
    bytes.push_back(static_cast<std::uint8_t>((value >> 16) & 0xff));
    bytes.push_back(static_cast<std::uint8_t>((value >> 24) & 0xff));
}

char ascii_lower(char value) noexcept {
    if (value >= 'A' && value <= 'Z') {
        return static_cast<char>(value - 'A' + 'a');
    }
    return value;
}

bool equals_ascii_case_insensitive(std::string_view left, std::string_view right) noexcept {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (ascii_lower(left[index]) != ascii_lower(right[index])) {
            return false;
        }
    }
    return true;
}

bool is_supported_name_character(unsigned char value) noexcept {
    return (value >= 'A' && value <= 'Z') ||
           (value >= 'a' && value <= 'z') ||
           (value >= '0' && value <= '9') || value == '_' || value == ' ';
}

void validate_name(const std::filesystem::path& path,
                   std::string_view name,
                   const char* kind) {
    if (name.empty() || name.size() > 64 || name.front() == ' ' || name.back() == ' ') {
        unsupported_operation(path, kind);
    }
    if (!std::all_of(name.begin(), name.end(), [](unsigned char value) {
            return is_supported_name_character(value);
        })) {
        unsupported_operation(path, kind);
    }
}

void validate_table_builder(const std::filesystem::path& path,
                            const TableBuilder& table,
                            EngineVersion engine) {
    validate_name(path,
                  table.name(),
                  "Table names currently support 1-64 ASCII letters, digits, spaces, and underscores");
    if (table.columns().empty() || table.columns().size() > 255) {
        unsupported_operation(path, "A Jet4 table must contain between 1 and 255 columns");
    }
    if (table.name().size() >= 4 && equals_ascii_case_insensitive(table.name().substr(0, 4), "MSys")) {
        unsupported_operation(path, "User table names beginning with MSys are reserved");
    }

    std::vector<std::string_view> names;
    names.reserve(table.columns().size());
    for (const auto& column : table.columns()) {
        validate_name(path,
                      column.name(),
                      "Column names currently support 1-64 ASCII letters, digits, spaces, and underscores");
        if (jet4_fixed_type(column.type()) == nullptr && jet4_variable_type(column.type()) == nullptr &&
            !jet4_is_boolean_type(column.type())) {
            unsupported_operation(path,
                                 "Initial table creation supports BOOLEAN, BYTE, SHORT, LONG, MONEY, SINGLE, DOUBLE, SHORT_DATE_TIME, GUID, TEXT, BINARY, MEMO, OLE, LONG LONG, EXT_DATE_TIME, and BIG_BINARY columns only");
        }
        if (column.text_sort_order() && column.type() != DataType::text &&
            column.type() != DataType::memo) {
            unsupported_operation(path, "A text sort order can only be set on TEXT or MEMO columns");
        }
        if ((column.precision() || column.scale()) && column.type() != DataType::numeric) {
            unsupported_operation(path, "A precision or scale can only be set on a NUMERIC column");
        }
        if (column.type() == DataType::numeric) {
            const auto precision = column.precision().value_or(18);
            const auto scale = column.scale().value_or(0);
            if (precision < 1 || precision > 28) {
                unsupported_operation(path, "A NUMERIC precision must be between 1 and 28");
            }
            if (scale > 28) {
                unsupported_operation(path, "A NUMERIC scale must be between 0 and 28");
            }
        }
        if (column.type() == DataType::int64 && engine == EngineVersion::jet4) {
            unsupported_operation(path, "LONG LONG columns are ACE-only and cannot be created in a Jet4 V2000/V2003 file");
        }
        if (column.auto_number() && column.type() != DataType::int32) {
            unsupported_operation(path, "Only LONG columns can be AutoNumber columns");
        }
        if (std::any_of(names.begin(), names.end(), [&](std::string_view previous) {
                return equals_ascii_case_insensitive(previous, column.name());
            })) {
            unsupported_operation(path, "Column names must be unique without regard to ASCII letter case");
        }
        names.push_back(column.name());
    }

    if (table.indexes().size() > maximum_indexes_per_table) {
        unsupported_operation(path, "A Jet4 table supports at most 32 user indexes");
    }
    std::vector<std::string_view> index_names;
    index_names.reserve(table.indexes().size());
    bool has_primary_key = false;
    for (const auto& index : table.indexes()) {
        validate_name(path,
                      index.name(),
                      "Index names currently support 1-64 ASCII letters, digits, spaces, and underscores");
        if (std::any_of(index_names.begin(), index_names.end(), [&](std::string_view previous) {
                return equals_ascii_case_insensitive(previous, index.name());
            })) {
            unsupported_operation(path, "Index names must be unique without regard to ASCII letter case");
        }
        index_names.push_back(index.name());
        if (index.primary_key()) {
            if (has_primary_key) {
                unsupported_operation(path, "A table can have only one primary key index");
            }
            has_primary_key = true;
        }
        if (index.columns().empty() || index.columns().size() > maximum_index_columns) {
            unsupported_operation(path, "A Jet4 index must have between 1 and 10 columns");
        }
        std::set<std::string_view> indexed_names;
        for (const auto& indexed : index.columns()) {
            const auto column = std::find_if(table.columns().begin(), table.columns().end(),
                                             [&](const ColumnBuilder& candidate) {
                                                 return candidate.name() == indexed.name;
                                             });
            if (column == table.columns().end()) {
                unsupported_operation(path, "An index references a column that the table does not declare");
            }
            if (!indexed_names.insert(indexed.name).second) {
                unsupported_operation(path, "An index must not declare the same column twice");
            }
            if (column->type() == DataType::ole) {
                unsupported_operation(path, "Jet4 cannot index OLE columns");
            }
            if (column->type() == DataType::numeric) {
                unsupported_operation(path, "Jet4 NUMERIC index keys are not yet writable");
            }
            if (column->type() == DataType::int64) {
                unsupported_operation(path, "LONG LONG index keys are not yet writable");
            }
            if (column->type() == DataType::text || column->type() == DataType::memo) {
                const auto requested_order = column->text_sort_order().value_or(TextSortOrder{1033, 0});
                const Jet4TextSortOrder stored_order{
                    requested_order.lcid,
                    static_cast<std::uint8_t>(requested_order.version),
                };
                if (!jet4_text_sort_order_supported(stored_order)) {
                    unsupported_operation(path, "Unsupported collating sort order for TEXT or MEMO index");
                }
            }
        }
    }
}

std::vector<std::uint8_t> encode_utf16le_ascii(std::string_view value) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(value.size() * 2);
    for (unsigned char character : value) {
        bytes.push_back(character);
        bytes.push_back(0);
    }
    return bytes;
}

std::vector<std::uint8_t> encode_int32_index_key(std::int32_t value) {
    const std::uint32_t unsigned_value = static_cast<std::uint32_t>(value);
    std::vector<std::uint8_t> key{
        0x7f,
        static_cast<std::uint8_t>(((unsigned_value >> 24) & 0xff) ^ 0x80),
        static_cast<std::uint8_t>((unsigned_value >> 16) & 0xff),
        static_cast<std::uint8_t>((unsigned_value >> 8) & 0xff),
        static_cast<std::uint8_t>(unsigned_value & 0xff),
    };
    return key;
}

std::vector<std::uint8_t> encode_parent_name_index_key(std::int32_t parent_id,
                                                      std::string_view table_name,
                                                      const ColumnDefinition& name_column) {
    auto key = encode_int32_index_key(parent_id);
    // The MSysObjects.Name column uses General Legacy in Jet4 and General in ACE; encode the key
    // with the column's own collation so Jackcess' catalog lookup finds the new object.
    const auto name_key = encode_jet4_index_key(name_column, Value{std::string(table_name)}, false);
    key.insert(key.end(), name_key.begin(), name_key.end());
    return key;
}

std::size_t find_system_index(const std::filesystem::path& path,
                              const TableDefinition& definition,
                              std::string_view name) {
    for (const auto& logical : definition.indexes) {
        if (!equals_ascii_case_insensitive(logical.name, name)) {
            continue;
        }
        if (logical.index_data_number >= definition.physical_indexes.size()) {
            corrupted_file(path, 2, "MSysObjects index references missing physical index data");
        }
        return logical.index_data_number;
    }
    unsupported_operation(path, "MSysObjects is missing an index required for table creation");
}

const ColumnDefinition& find_column(const std::filesystem::path& path,
                                    const TableDefinition& definition,
                                    std::string_view name,
                                    std::uint8_t expected_type) {
    const auto column = std::find_if(definition.columns.begin(), definition.columns.end(), [&](const auto& value) {
        return equals_ascii_case_insensitive(value.name, name);
    });
    if (column == definition.columns.end() || column->type != expected_type) {
        corrupted_file(path, 2, "MSysObjects is missing a required column or has an incompatible type");
    }
    return *column;
}

std::vector<std::uint8_t> database_timestamp_bytes() {
    using namespace std::chrono;
    constexpr double unix_epoch_access_days = 25569.0;
    constexpr double seconds_per_day = 86400.0;
    const auto now = system_clock::now().time_since_epoch();
    const double access_days = unix_epoch_access_days + duration<double>(now).count() / seconds_per_day;
    std::uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(access_days));
    std::memcpy(&bits, &access_days, sizeof(bits));
    std::vector<std::uint8_t> bytes(8);
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<std::uint8_t>((bits >> (index * 8)) & 0xff);
    }
    return bytes;
}

std::vector<std::uint8_t> read_database_owner(const PageFile& file,
                                             const TableDefinition& system_definition,
                                             const std::vector<SystemCatalogObject>& objects) {
    const auto owner_object = std::find_if(objects.begin(), objects.end(), [](const auto& object) {
        return object.name && equals_ascii_case_insensitive(*object.name, "MSysDb") &&
               object.type && *object.type == database_properties_object_type;
    });
    if (owner_object != objects.end()) {
        const auto owner_column = std::find_if(system_definition.columns.begin(), system_definition.columns.end(),
                                               [](const auto& column) {
            return equals_ascii_case_insensitive(column.name, "Owner") && column.type == binary_type;
        });
        if (owner_column != system_definition.columns.end()) {
            TableRowReader reader(file, "MSysObjects", system_definition);
            const auto owner_row = reader.read_at(owner_object->page_number, owner_object->row_number);
            if (owner_column->column_number < owner_row.columns.size() &&
                owner_row.columns[owner_column->column_number].bytes &&
                !owner_row.columns[owner_column->column_number].bytes->empty()) {
                return *owner_row.columns[owner_column->column_number].bytes;
            }
        }
    }
    return {0xa6, 0x33};
}

std::vector<std::uint8_t> build_system_catalog_row(const std::filesystem::path& path,
                                                   const TableDefinition& definition,
                                                   std::int32_t object_id,
                                                   std::int32_t parent_id,
                                                   std::string_view table_name,
                                                   const std::vector<std::uint8_t>& owner,
                                                   const std::vector<std::uint8_t>& timestamp) {
    const auto& id_column = find_column(path, definition, "Id", long_type);
    const auto& parent_column = find_column(path, definition, "ParentId", long_type);
    const auto& name_column = find_column(path, definition, "Name", text_type);
    const auto& type_column = find_column(path, definition, "Type", short_type);
    const auto& create_column = find_column(path, definition, "DateCreate", date_type);
    const auto& update_column = find_column(path, definition, "DateUpdate", date_type);
    const auto& owner_column = find_column(path, definition, "Owner", binary_type);
    const auto& flags_column = find_column(path, definition, "Flags", long_type);
    if (definition.maximum_column_count > 255 || definition.variable_column_count == 0) {
        corrupted_file(path, 2, "MSysObjects has an unsupported row layout");
    }

    std::vector<std::optional<std::vector<std::uint8_t>>> values(definition.maximum_column_count);
    auto set_bytes = [&](const ColumnDefinition& column, std::vector<std::uint8_t> bytes) {
        if (column.column_number >= values.size()) {
            corrupted_file(path, 2, "MSysObjects column number exceeds its row column count");
        }
        values[column.column_number] = std::move(bytes);
    };
    auto int32_bytes = [](std::int32_t value) {
        std::vector<std::uint8_t> bytes;
        append_u32(bytes, static_cast<std::uint32_t>(value));
        return bytes;
    };
    auto int16_bytes = [](std::int16_t value) {
        std::vector<std::uint8_t> bytes;
        append_u16(bytes, static_cast<std::uint16_t>(value));
        return bytes;
    };

    set_bytes(id_column, int32_bytes(object_id));
    set_bytes(parent_column, int32_bytes(parent_id));
    set_bytes(name_column, encode_utf16le_ascii(table_name));
    set_bytes(type_column, int16_bytes(table_object_type));
    set_bytes(create_column, timestamp);
    set_bytes(update_column, timestamp);
    set_bytes(owner_column, owner);
    set_bytes(flags_column, int32_bytes(0));

    std::uint64_t fixed_data_size = 0;
    std::vector<const ColumnDefinition*> variable_columns(definition.variable_column_count, nullptr);
    for (const auto& column : definition.columns) {
        if ((column.flags & 0x01) != 0) {
            fixed_data_size = std::max(fixed_data_size,
                                       static_cast<std::uint64_t>(column.fixed_data_offset) + column.length);
        } else {
            if (column.variable_table_index >= variable_columns.size() ||
                variable_columns[column.variable_table_index] != nullptr) {
                corrupted_file(path, 2, "MSysObjects variable columns have inconsistent offsets");
            }
            variable_columns[column.variable_table_index] = &column;
        }
    }
    if (std::any_of(variable_columns.begin(), variable_columns.end(), [](const auto* column) {
            return column == nullptr;
        })) {
        corrupted_file(path, 2, "MSysObjects has a gap in its variable column offsets");
    }

    const std::uint64_t null_mask_size = (static_cast<std::uint64_t>(definition.maximum_column_count) + 7) / 8;
    std::vector<std::uint8_t> row(2 + static_cast<std::size_t>(fixed_data_size), 0);
    write_u16(row, 0, definition.maximum_column_count);
    std::vector<std::uint8_t> null_mask(static_cast<std::size_t>(null_mask_size), 0);
    std::vector<std::optional<std::vector<std::uint8_t>>> variable_values(definition.variable_column_count);

    for (const auto& column : definition.columns) {
        const auto& value = values[column.column_number];
        if (!value) {
            continue;
        }
        null_mask[column.column_number / 8] |= static_cast<std::uint8_t>(1u << (column.column_number % 8));
        if ((column.flags & 0x01) != 0) {
            if (value->size() != column.length ||
                column.fixed_data_offset > fixed_data_size ||
                value->size() > fixed_data_size - column.fixed_data_offset) {
                corrupted_file(path, 2, "MSysObjects fixed value does not match its column layout");
            }
            std::copy(value->begin(), value->end(),
                      row.begin() + static_cast<std::ptrdiff_t>(2 + column.fixed_data_offset));
        } else {
            variable_values[column.variable_table_index] = value;
        }
    }

    std::vector<std::uint16_t> variable_offsets(definition.variable_column_count);
    for (std::size_t index = 0; index < variable_columns.size(); ++index) {
        if (row.size() > std::numeric_limits<std::uint16_t>::max()) {
            unsupported_operation(path, "MSysObjects row exceeds Jet4 variable-column offset limits");
        }
        variable_offsets[index] = static_cast<std::uint16_t>(row.size());
        if (variable_values[index]) {
            row.insert(row.end(), variable_values[index]->begin(), variable_values[index]->end());
        }
    }
    if (row.size() > std::numeric_limits<std::uint16_t>::max()) {
        unsupported_operation(path, "MSysObjects row exceeds Jet4 variable-column offset limits");
    }
    append_u16(row, static_cast<std::uint16_t>(row.size()));
    for (auto offset = variable_offsets.rbegin(); offset != variable_offsets.rend(); ++offset) {
        append_u16(row, *offset);
    }
    append_u16(row, definition.variable_column_count);
    row.insert(row.end(), null_mask.begin(), null_mask.end());
    return row;
}

std::vector<std::uint8_t> build_index_leaf_page(std::uint32_t page_size,
                                                std::uint32_t definition_page_number) {
    std::vector<std::uint8_t> page(page_size, 0);
    page[0] = static_cast<std::uint8_t>(PageType::index_leaf);
    page[1] = 0x01;
    write_u16(page, 2, static_cast<std::uint16_t>(page_size - index_entry_data_offset));
    write_u32(page, index_table_definition_offset, definition_page_number);
    return page;
}

std::uint64_t table_definition_size(const std::filesystem::path& path, const TableBuilder& table) {
    (void)path;
    std::uint64_t definition_size = table_definition_header_size +
                                   table.indexes().size() * index_row_count_block_size +
                                   table.columns().size() * column_definition_size +
                                   table.indexes().size() * (physical_index_block_size + logical_index_block_size) +
                                   table_definition_trailer_size;
    for (const auto& column : table.columns()) {
        definition_size += 2 + column.name().size() * 2;
    }
    for (const auto& index : table.indexes()) {
        definition_size += 2 + index.name().size() * 2;
    }
    const auto long_value_column_count = static_cast<std::uint64_t>(std::count_if(
        table.columns().begin(), table.columns().end(), [](const ColumnBuilder& column) {
            return jet4_is_long_value_type(column.type());
        }));
    return definition_size + long_value_column_count * 10;
}

// How many continuation pages a definition of `definition_size` bytes needs.
std::uint64_t table_definition_continuation_count(std::uint32_t page_size,
                                                  std::uint64_t definition_size) {
    if (definition_size <= page_size) {
        return 0;
    }
    const std::uint64_t capacity = page_size - 8;
    return (definition_size - page_size + capacity - 1) / capacity;
}

// Builds the first definition page followed by its continuation pages. The first page's next
// pointer is `first_continuation_page`, and each continuation points at the one after it.
std::vector<std::vector<std::uint8_t>> build_table_definition_pages(
    const std::filesystem::path& path,
    std::uint32_t page_size,
    std::uint32_t usage_map_page_number,
    std::uint32_t first_continuation_page,
    const std::vector<std::uint32_t>& index_root_pages,
    const TableBuilder& table) {
    const std::uint64_t index_count = table.indexes().size();
    if (index_root_pages.size() != index_count) {
        unsupported_operation(path, "Index root pages do not match the declared indexes");
    }
    const std::uint64_t definition_size = table_definition_size(path, table);
    if (definition_size > std::numeric_limits<std::uint32_t>::max()) {
        unsupported_operation(path, "Jet4 table definition exceeds the format's size field");
    }

    // The definition is built as one logical stream - the first page's header and body followed
    // by every continuation payload - and packed into pages at the end.
    std::vector<std::uint8_t> page(definition_size, 0);
    page[0] = static_cast<std::uint8_t>(PageType::table_definition);
    page[1] = 0x01;
    write_u32(page, 8, static_cast<std::uint32_t>(definition_size));
    write_u32(page, 12, table_definition_magic);
    write_u32(page, 16, 0);
    write_u32(page, 20, 0);
    page[24] = 0x01;
    page[40] = user_table_type;
    write_u16(page, 41, static_cast<std::uint16_t>(table.columns().size()));
    const std::uint16_t variable_column_count = static_cast<std::uint16_t>(std::count_if(
        table.columns().begin(), table.columns().end(), [](const ColumnBuilder& column) {
            return jet4_variable_type(column.type()) != nullptr;
        }));
    write_u16(page, 43, variable_column_count);
    write_u16(page, 45, static_cast<std::uint16_t>(table.columns().size()));
    write_u32(page, 47, static_cast<std::uint32_t>(index_count));
    write_u32(page, 51, static_cast<std::uint32_t>(index_count));
    page[55] = 0;
    write_u24_le(page, 56, usage_map_page_number);
    page[59] = 1;
    write_u24_le(page, 60, usage_map_page_number);

    // Index row-count blocks stay zero for a new table; column definitions follow them.
    std::uint64_t column_offset = table_definition_header_size + index_count * index_row_count_block_size;
    std::uint64_t fixed_data_offset = 0;
    std::uint16_t variable_table_index = 0;
    std::uint16_t long_value_table_index = static_cast<std::uint16_t>(std::count_if(
        table.columns().begin(), table.columns().end(), [](const ColumnBuilder& column) {
            return jet4_variable_type(column.type()) != nullptr && !jet4_is_long_value_type(column.type());
        }));
    for (std::size_t index = 0; index < table.columns().size(); ++index) {
        const auto& column = table.columns()[index];
        const bool boolean_column = jet4_is_boolean_type(column.type());
        const auto* storage = jet4_fixed_type(column.type());
        const auto* variable_storage = jet4_variable_type(column.type());
        if (!boolean_column && (storage == nullptr) == (variable_storage == nullptr)) {
            unsupported_operation(path, "Jet4 table has an unsupported column storage layout");
        }
        if (fixed_data_offset > std::numeric_limits<std::uint16_t>::max()) {
            unsupported_operation(path, "Jet4 table fixed data layout exceeds the format limit");
        }
        const std::uint16_t variable_index =
            storage != nullptr
                ? 0
                : (jet4_is_long_value_type(column.type())
                       ? long_value_table_index++
                       : (variable_storage != nullptr ? variable_table_index++ : 0));
        page[column_offset] = boolean_column
                                  ? jet4_boolean_type_code
                                  : (storage != nullptr ? storage->jet_type_code : variable_storage->jet_type_code);
        write_u32(page, column_offset + 1, table_definition_magic);
        write_u16(page, column_offset + 5, static_cast<std::uint16_t>(index));
        write_u16(page, column_offset + 7, variable_index);
        write_u16(page, column_offset + 9, static_cast<std::uint16_t>(index));
        page[column_offset + 11] = 0;
        page[column_offset + 12] = 0;
        write_u16(page, column_offset + 13, 0);
        if (const auto& sort_order = column.text_sort_order()) {
            write_u16(page, column_offset + 11, sort_order->lcid);
            page[column_offset + 14] = static_cast<std::uint8_t>(sort_order->version);
        }
        if (column.type() == DataType::numeric) {
            page[column_offset + 11] = column.precision().value_or(18);
            page[column_offset + 12] = column.scale().value_or(0);
        }
        page[column_offset + 15] = static_cast<std::uint8_t>(
            (boolean_column || storage != nullptr ? 0x03 : 0x02) |
            (column.auto_number() ? 0x04 : 0x00));
        page[column_offset + 16] = 0;
        write_u32(page, column_offset + 17, 0);
        write_u16(page,
                  column_offset + 21,
                  storage != nullptr ? static_cast<std::uint16_t>(fixed_data_offset) : 0);
        const std::uint16_t column_size =
            boolean_column
                ? 1
                : (storage != nullptr ? storage->byte_size : variable_storage->maximum_byte_size);
        write_u16(page, column_offset + 23, column_size);
        if (storage != nullptr) {
            fixed_data_offset += storage->byte_size;
        }
        column_offset += column_definition_size;
    }

    for (const auto& column : table.columns()) {
        const std::uint16_t encoded_name_size = static_cast<std::uint16_t>(column.name().size() * 2);
        write_u16(page, column_offset, encoded_name_size);
        column_offset += 2;
        for (unsigned char character : column.name()) {
            page[column_offset++] = character;
            page[column_offset++] = 0;
        }
    }

    for (std::size_t index = 0; index < index_count; ++index) {
        const auto& declaration = table.indexes()[index];
        write_u32(page, column_offset, physical_index_magic);
        for (std::uint16_t entry = 0; entry < maximum_index_columns; ++entry) {
            const std::uint64_t entry_offset = column_offset + 4 + static_cast<std::uint64_t>(entry) * 3;
            if (entry >= declaration.columns().size()) {
                write_u16(page, entry_offset, unused_index_column);
                continue;
            }
            const auto& indexed = declaration.columns()[entry];
            const auto column = std::find_if(table.columns().begin(), table.columns().end(),
                                             [&](const ColumnBuilder& candidate) {
                                                 return candidate.name() == indexed.name;
                                             });
            write_u16(page, entry_offset,
                      static_cast<std::uint16_t>(std::distance(table.columns().begin(), column)));
            page[entry_offset + 2] = indexed.ascending ? ascending_index_column_flag : 0;
        }
        page[column_offset + 34] = static_cast<std::uint8_t>(2 + index);
        write_u24_le(page, column_offset + 35, usage_map_page_number);
        write_u32(page, column_offset + 38, index_root_pages[index]);
        write_u32(page, column_offset + 42, 0);
        page[column_offset + 46] = static_cast<std::uint8_t>((declaration.unique() ? 0x01 : 0) |
                                                             (declaration.ignore_nulls() ? 0x02 : 0) |
                                                             (declaration.required() ? 0x08 : 0));
        page[column_offset + 47] = 0;
        write_u32(page, column_offset + 48, 0);
        column_offset += physical_index_block_size;
    }

    for (std::size_t index = 0; index < index_count; ++index) {
        write_u32(page, column_offset, table_definition_magic);
        write_u32(page, column_offset + 4, static_cast<std::uint32_t>(index));
        write_u32(page, column_offset + 8, static_cast<std::uint32_t>(index));
        page[column_offset + 12] = 0;
        write_u32(page, column_offset + 13, 0xffffffffu);
        write_u32(page, column_offset + 17, 0);
        page[column_offset + 21] = 0;
        page[column_offset + 22] = 0;
        page[column_offset + 23] = table.indexes()[index].primary_key() ? primary_index_type : 0;
        write_u32(page, column_offset + 24, 0);
        column_offset += logical_index_block_size;
    }

    for (const auto& index : table.indexes()) {
        const std::uint16_t encoded_name_size = static_cast<std::uint16_t>(index.name().size() * 2);
        write_u16(page, column_offset, encoded_name_size);
        column_offset += 2;
        for (unsigned char character : index.name()) {
            page[column_offset++] = character;
            page[column_offset++] = 0;
        }
    }

    std::uint16_t long_value_map_row = static_cast<std::uint16_t>(2 + index_count);
    for (std::size_t index = 0; index < table.columns().size(); ++index) {
        const auto& column = table.columns()[index];
        if (!jet4_is_long_value_type(column.type())) {
            continue;
        }
        write_u16(page, column_offset, static_cast<std::uint16_t>(index));
        page[column_offset + 2] = static_cast<std::uint8_t>(long_value_map_row);
        write_u24_le(page, column_offset + 3, usage_map_page_number);
        page[column_offset + 6] = static_cast<std::uint8_t>(long_value_map_row + 1);
        write_u24_le(page, column_offset + 7, usage_map_page_number);
        long_value_map_row = static_cast<std::uint16_t>(long_value_map_row + 2);
        column_offset += 10;
    }
    page[column_offset++] = 0xff;
    page[column_offset] = 0xff;

    const std::uint64_t continuation_capacity = page_size - 8;
    std::uint64_t continuation_count = 0;
    if (page.size() > page_size) {
        continuation_count =
            (page.size() - page_size + continuation_capacity - 1) / continuation_capacity;
    }

    std::vector<std::vector<std::uint8_t>> pages;
    pages.reserve(static_cast<std::size_t>(1 + continuation_count));
    std::vector<std::uint8_t> first_page(page_size, 0);
    // A definition shorter than a page only fills the head of the first page; the rest stays
    // zeroed rather than reading past the stream.
    std::copy(page.begin(),
              page.begin() + static_cast<std::ptrdiff_t>(std::min<std::uint64_t>(page_size, page.size())),
              first_page.begin());
    write_u32(first_page, 4,
              continuation_count == 0 ? 0u : static_cast<std::uint32_t>(first_continuation_page));
    write_u16(first_page, 2,
              static_cast<std::uint16_t>(page_size >= page.size() + 8 ? page_size - page.size() - 8 : 0));
    pages.push_back(std::move(first_page));

    for (std::uint64_t position = 0; position < continuation_count; ++position) {
        const std::uint64_t begin = page_size + position * continuation_capacity;
        const std::uint64_t end = std::min<std::uint64_t>(begin + continuation_capacity, page.size());
        const std::uint64_t used = end - begin;
        std::vector<std::uint8_t> continuation(page_size, 0);
        continuation[0] = static_cast<std::uint8_t>(PageType::table_definition);
        continuation[1] = 0x01;
        const std::uint64_t free_space = continuation_capacity >= used + 8
                                             ? continuation_capacity - used - 8
                                             : 0;
        write_u16(continuation, 2, static_cast<std::uint16_t>(free_space));
        write_u32(continuation, 4,
                  position + 1 < continuation_count
                      ? static_cast<std::uint32_t>(first_continuation_page + position + 1)
                      : 0u);
        std::copy(page.begin() + static_cast<std::ptrdiff_t>(begin),
                  page.begin() + static_cast<std::ptrdiff_t>(end), continuation.begin() + 8);
        pages.push_back(std::move(continuation));
    }
    return pages;
}

std::vector<std::uint8_t> build_usage_map_page(const std::filesystem::path& path,
                                              std::uint32_t page_size,
                                              const std::vector<std::uint32_t>& index_root_pages,
                                              const TableBuilder& table) {
    constexpr std::uint64_t usage_map_row_size = 69;
    const auto long_value_columns = static_cast<std::uint64_t>(std::count_if(
        table.columns().begin(), table.columns().end(), [](const ColumnBuilder& column) {
            return jet4_is_long_value_type(column.type());
        }));
    if (index_root_pages.size() != table.indexes().size()) {
        unsupported_operation(path, "Index root pages do not match the declared indexes");
    }
    const std::uint64_t usage_map_count = 2 + index_root_pages.size() + long_value_columns * 2;
    if (usage_map_count > 255) {
        unsupported_operation(path, "Too many indexes or Memo/OLE columns for one Jet4 usage-map page");
    }
    if (2 + index_root_pages.size() > 255) {
        unsupported_operation(path, "Too many indexes for one Jet4 usage-map page");
    }
    const std::uint64_t directory_size = usage_map_count * 2;
    const std::uint64_t header_size = data_page_row_directory_offset;
    const std::uint64_t total_row_size = usage_map_count * usage_map_row_size;
    if (header_size + directory_size + total_row_size > page_size) {
        unsupported_operation(path, "The Jet4 usage-map declarations do not fit on one page");
    }

    std::vector<std::uint8_t> page(page_size, 0);
    page[0] = static_cast<std::uint8_t>(PageType::data);
    page[1] = 0x01;
    const std::uint16_t free_space = static_cast<std::uint16_t>(page_size - header_size - directory_size - total_row_size);
    write_u16(page, 2, free_space);
    write_u16(page, data_page_row_count_offset, usage_map_count);

    for (std::uint64_t row_number = 0; row_number < usage_map_count; ++row_number) {
        const std::uint16_t row_start = static_cast<std::uint16_t>(page_size - (row_number + 1) * usage_map_row_size);
        write_u16(page, data_page_row_directory_offset + row_number * 2, row_start);
        page[row_start] = row_number == 0 ? 0x01 : 0x00;
    }
    // Each user index owns its root leaf page through an inline map on this page.
    for (std::size_t index = 0; index < index_root_pages.size(); ++index) {
        const std::uint16_t row_start =
            static_cast<std::uint16_t>(page_size - (2 + index + 1) * usage_map_row_size);
        write_u32(page, row_start + 1, index_root_pages[index]);
        page[row_start + 5] = 0x01;
    }
    return page;
}

struct AppendedSystemCatalogRow {
    std::uint64_t page_number;
    std::uint8_t row_number;
    std::vector<std::uint8_t> page;
    bool new_page;
};

AppendedSystemCatalogRow append_system_catalog_row(const std::filesystem::path& path,
                                                   const PageFile& file,
                                                   const TableDefinition& system_definition,
                                                   const std::vector<SystemCatalogObject>& objects,
                                                   std::int32_t object_id,
                                                   std::int32_t parent_id,
                                                   std::string_view table_name,
                                                   std::uint64_t new_page_number) {
    const auto owner = read_database_owner(file, system_definition, objects);
    const auto timestamp = database_timestamp_bytes();
    const auto row = build_system_catalog_row(path,
                                              system_definition,
                                              object_id,
                                              parent_id,
                                              table_name,
                                              owner,
                                              timestamp);

    const auto owned_pages = read_usage_map_pages(file, system_definition.owned_pages);
    for (const std::uint64_t page_number : owned_pages) {
        const auto page = file.read_page(page_number);
        if (page[0] != static_cast<std::uint8_t>(PageType::data)) {
            corrupted_file(path, page_number, "MSysObjects Usage Map references a non-data page");
        }
        const std::uint16_t count = read_u16(page, data_page_row_count_offset);
        if (count >= 255) {
            continue;
        }
        const std::uint64_t directory_end =
            data_page_row_directory_offset + static_cast<std::uint64_t>(count + 1) * 2;
        const std::uint16_t last_row_start = count == 0
                                                 ? static_cast<std::uint16_t>(page.size())
                                                 : static_cast<std::uint16_t>(read_u16(
                                                       page,
                                                       data_page_row_directory_offset + static_cast<std::uint64_t>(count - 1) * 2) &
                                                                           0x1fff);
        if (row.size() > last_row_start || last_row_start - row.size() < directory_end) {
            continue;
        }

        auto updated = page;
        const auto start_offset = static_cast<std::uint16_t>(last_row_start - row.size());
        std::copy(row.begin(), row.end(), updated.begin() + start_offset);
        write_u16(updated,
                  data_page_row_directory_offset + static_cast<std::uint64_t>(count) * 2,
                  start_offset);
        write_u16(updated, data_page_row_count_offset, static_cast<std::uint16_t>(count + 1));
        write_u16(updated, 2, static_cast<std::uint16_t>(start_offset - directory_end));
        return {page_number, static_cast<std::uint8_t>(count), std::move(updated), false};
    }

    if (new_page_number >= 0x1000000 || row.size() + data_page_row_directory_offset + 2 > file.format().page_size) {
        unsupported_operation(path, "MSysObjects catalog row cannot fit on a new Jet4 data page");
    }
    std::vector<std::uint8_t> new_page(file.format().page_size, 0);
    new_page[0] = static_cast<std::uint8_t>(PageType::data);
    new_page[1] = 0x01;
    write_u32(new_page, data_page_table_definition_offset, 2);
    write_u16(new_page, data_page_row_count_offset, 0);
    const auto row_start = static_cast<std::uint16_t>(new_page.size() - row.size());
    std::copy(row.begin(), row.end(), new_page.begin() + row_start);
    write_u16(new_page, data_page_row_directory_offset, row_start);
    write_u16(new_page, data_page_row_count_offset, 1);
    write_u16(new_page, 2, static_cast<std::uint16_t>(row_start - data_page_row_directory_offset - 2));
    return {new_page_number, 0, std::move(new_page), true};
}

void add_system_owned_page(
    const std::filesystem::path& path,
    const PageFile& file,
    const UsageMapReference& reference,
    std::map<std::uint64_t, std::vector<std::uint8_t>>& page_updates,
    std::vector<std::pair<std::uint64_t, std::vector<std::uint8_t>>>& appended_system_pages,
    std::uint64_t& next_new_page_number,
    std::uint64_t page_number) {
    auto [update, inserted] = page_updates.try_emplace(reference.page_number);
    if (inserted) {
        update->second = file.read_page(reference.page_number);
    }
    auto& page = update->second;
    const auto parsed = parse_data_page(file, reference.page_number, page);
    if (reference.row_number >= parsed.rows.size()) {
        corrupted_file(path, reference.page_number, "MSysObjects owned-page map row is outside its page");
    }
    const auto& declaration = parsed.rows[reference.row_number];
    if (declaration.deleted || declaration.overflow || declaration.bytes.size() < 5 ||
        (declaration.bytes[0] != 0 && declaration.bytes[0] != 1)) {
        unsupported_operation(path, "MSysObjects owned-page map has an unsupported representation");
    }
    auto bytes = declaration.bytes;
    const std::uint64_t bitmap_offset = 4;
    const std::uint64_t pages_per_bitmap = (file.format().page_size - bitmap_offset) * 8;
    const std::uint64_t slots = (bytes.size() - 1) / 4;
    const auto add_reference_bit = [&](std::uint64_t owned_page_number) {
        const std::uint64_t slot = owned_page_number / pages_per_bitmap;
        if (slot >= slots) {
            unsupported_operation(path, "MSysObjects owned-page map has no reference slot for this page");
        }
        const std::uint64_t pointer = 1 + slot * 4;
        std::uint32_t bitmap_page_number = read_u32(bytes, pointer);
        if (bitmap_page_number == 0) {
            if (next_new_page_number >= 0x1000000) {
                unsupported_operation(path, "MSysObjects usage bitmap exceeds the three-byte page limit");
            }
            bitmap_page_number = static_cast<std::uint32_t>(next_new_page_number++);
            write_u32(bytes, pointer, bitmap_page_number);
            std::vector<std::uint8_t> bitmap(file.format().page_size, 0);
            bitmap[0] = static_cast<std::uint8_t>(PageType::usage_map);
            bitmap[1] = 1;
            auto [bitmap_update, bitmap_inserted] =
                page_updates.emplace(bitmap_page_number, std::move(bitmap));
            if (!bitmap_inserted) {
                corrupted_file(path, bitmap_page_number,
                               "New MSysObjects usage bitmap page is already staged");
            }
            appended_system_pages.emplace_back(bitmap_page_number, bitmap_update->second);
        }
        if (bitmap_page_number >= file.page_count() && page_updates.find(bitmap_page_number) == page_updates.end()) {
            corrupted_file(path, reference.page_number,
                           "MSysObjects owned-page map references an unstaged bitmap outside the database");
        }
        auto [bitmap_update, bitmap_inserted] = page_updates.try_emplace(bitmap_page_number);
        if (bitmap_inserted) {
            bitmap_update->second = file.read_page(bitmap_page_number);
        }
        auto& bitmap = bitmap_update->second;
        if (bitmap.size() != file.format().page_size ||
            bitmap[0] != static_cast<std::uint8_t>(PageType::usage_map)) {
            corrupted_file(path, bitmap_page_number,
                           "MSysObjects owned-page bitmap has an invalid page type");
        }
        const std::uint64_t bit = owned_page_number % pages_per_bitmap;
        auto& byte = bitmap[bitmap_offset + bit / 8];
        const auto mask = static_cast<std::uint8_t>(1u << (bit % 8));
        if ((byte & mask) != 0) {
            corrupted_file(path, reference.page_number, "New MSysObjects page is already owned");
        }
        byte |= mask;
        const auto appended_page = std::find_if(appended_system_pages.begin(),
                                                appended_system_pages.end(),
                                                [&](const auto& appended) {
                                                    return appended.first == bitmap_page_number;
                                                });
        if (appended_page != appended_system_pages.end()) {
            appended_page->second = bitmap;
        }
    };

    if (bytes[0] == 0) {
        if (bytes.size() < 5) {
            corrupted_file(path, reference.page_number, "Inline MSysObjects owned-page map is truncated");
        }
        const std::uint64_t first_page = read_u32(bytes, 1);
        const std::uint64_t capacity = (bytes.size() - 5) * 8;
        if (page_number >= first_page && page_number - first_page < capacity) {
            const std::uint64_t bit = page_number - first_page;
            auto& byte = bytes[5 + bit / 8];
            const auto mask = static_cast<std::uint8_t>(1u << (bit % 8));
            if ((byte & mask) != 0) {
                corrupted_file(path, reference.page_number, "New MSysObjects page is already owned");
            }
            byte |= mask;
        } else {
            std::set<std::uint64_t> owned_pages;
            for (std::uint64_t byte_index = 0; byte_index < bytes.size() - 5; ++byte_index) {
                for (std::uint8_t bit = 0; bit < 8; ++bit) {
                    if ((bytes[5 + byte_index] & static_cast<std::uint8_t>(1u << bit)) != 0) {
                        owned_pages.insert(first_page + byte_index * 8 + bit);
                    }
                }
            }
            owned_pages.insert(page_number);
            std::fill(bytes.begin(), bytes.end(), 0);
            bytes[0] = 1;
            for (const auto owned_page_number : owned_pages) {
                add_reference_bit(owned_page_number);
            }
        }
    } else {
        bytes[0] = 1;
        add_reference_bit(page_number);
    }
    std::copy(bytes.begin(), bytes.end(), page.begin() + declaration.start_offset);
}

struct NamedIndex {
    std::size_t physical_index_number;
    std::uint32_t root_page_number;
};

NamedIndex find_named_index(const std::filesystem::path& path,
                            const TableDefinition& definition,
                            std::string_view name) {
    const std::size_t physical_index_number = find_system_index(path, definition, name);
    const auto& physical = definition.physical_indexes[physical_index_number];
    if (physical.root_page_number == 0) {
        unsupported_operation(path, "MSysObjects system index has no root page");
    }
    return {physical_index_number, physical.root_page_number};
}

}

void create_jet4_table(const std::filesystem::path& path,
                       EngineVersion engine,
                       const TableBuilder& table,
                       PageWriteUndo* undo) {
    validate_table_builder(path, table, engine);
    if (!has_jet4_page_layout(engine)) {
        unsupported_operation(path, "Table schema creation currently supports Jet4/ACE files only");
    }

    std::map<std::uint64_t, std::vector<std::uint8_t>> page_updates;
    GlobalUsagePageUpdates global_updates;
    std::vector<std::uint64_t> global_bitmap_pages;
    std::vector<std::pair<std::uint64_t, std::vector<std::uint8_t>>> appended_system_pages;
    std::vector<std::vector<std::uint8_t>> table_definition_pages;
    std::vector<std::uint8_t> usage_map_page;
    std::vector<std::uint32_t> index_root_pages;
    std::optional<std::pair<std::uint64_t, std::vector<std::uint8_t>>> appended_system_catalog_page;
    std::uint64_t expected_page_count = 0;
    std::uint64_t table_definition_page_number = 0;
    std::uint64_t usage_map_page_number = 0;
    std::uint64_t first_continuation_page_number = 0;
    std::uint64_t next_new_system_page_number = 0;

    {
        const PageFile file = PageFile::open(path);
        if (!has_jet4_page_layout(file.format().version) || file.format().page_size != 4096 ||
            file.format().version != engine) {
            unsupported_operation(path, "Table schema creation requires a Jet4 or ACE 4 KB page database");
        }
        expected_page_count = file.page_count();
        const std::uint64_t continuation_count =
            table_definition_continuation_count(static_cast<std::uint32_t>(file.format().page_size),
                                                table_definition_size(path, table));
        table_definition_page_number = expected_page_count;
        first_continuation_page_number = expected_page_count + 1;
        usage_map_page_number = first_continuation_page_number + continuation_count;
        const std::uint64_t new_page_count = 2 + continuation_count + table.indexes().size();
        if (expected_page_count + new_page_count > 0x1000000) {
            unsupported_operation(path, "Jet4 table creation exceeds the three-byte page-reference limit");
        }
        for (std::size_t index = 0; index < table.indexes().size(); ++index) {
            index_root_pages.push_back(
                static_cast<std::uint32_t>(usage_map_page_number + 1 + index));
        }

        const TableDefinition system_definition = read_table_definition(file, 2);
        const auto objects = read_system_catalog_objects(file, system_definition);
        for (const auto& object : objects) {
            if (object.name && equals_ascii_case_insensitive(*object.name, table.name())) {
                unsupported_operation(path, "A table or system object with this name already exists");
            }
        }

        const auto parent = std::find_if(objects.begin(), objects.end(), [](const auto& object) {
            return object.name && equals_ascii_case_insensitive(*object.name, "Tables") &&
                   object.type && *object.type == directory_object_type && object.id;
        });
        if (parent == objects.end()) {
            corrupted_file(path, 2, "MSysObjects has no Tables directory object");
        }
        if (table_definition_page_number > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) {
            unsupported_operation(path, "Jet4 table definition page cannot be represented as an object ID");
        }

        auto catalog_row = append_system_catalog_row(
            path,
            file,
            system_definition,
            objects,
            static_cast<std::int32_t>(table_definition_page_number),
            *parent->id,
            table.name(),
            expected_page_count + new_page_count);
        const auto catalog_row_page_number = static_cast<std::uint32_t>(catalog_row.page_number);
        const auto catalog_row_number = catalog_row.row_number;
        if (catalog_row.new_page) {
            appended_system_catalog_page.emplace(catalog_row.page_number, std::move(catalog_row.page));
            next_new_system_page_number = catalog_row.page_number + 1;
            add_system_owned_page(path,
                                  file,
                                  system_definition.owned_pages,
                                  page_updates,
                                  appended_system_pages,
                                  next_new_system_page_number,
                                  catalog_row.page_number);
        } else {
            page_updates.insert_or_assign(catalog_row.page_number, std::move(catalog_row.page));
            next_new_system_page_number = expected_page_count + new_page_count;
        }
        if (system_definition.row_count == std::numeric_limits<std::uint32_t>::max()) {
            unsupported_operation(path, "MSysObjects row count is exhausted");
        }

        const NamedIndex parent_name_index = find_named_index(path, system_definition, "ParentIdName");
        const NamedIndex id_index = find_named_index(path, system_definition, "Id");
        if (parent_name_index.physical_index_number == id_index.physical_index_number) {
            corrupted_file(path, 2, "MSysObjects ParentIdName and Id indexes share physical index data");
        }

        const auto name_column = std::find_if(system_definition.columns.begin(),
                                              system_definition.columns.end(),
                                              [](const auto& column) {
            return column.name == "Name" && column.type == 0x0a;
        });
        if (name_column == system_definition.columns.end() || !name_column->text_sort_order) {
            unsupported_operation(path, "MSysObjects does not expose a writable Name column");
        }

        const auto insert_system_index_entry = [&](const NamedIndex& index,
                                                   std::vector<std::uint8_t> key) {
            const auto& physical = system_definition.physical_indexes[index.physical_index_number];
            Jet4IndexEntry entry;
            entry.key = std::move(key);
            entry.row_page_number = catalog_row_page_number;
            entry.row_number = catalog_row_number;
            const auto applied = apply_jet4_index_changes(
                file,
                "MSysObjects",
                2,
                index.root_page_number,
                next_new_system_page_number,
                {},
                {entry},
                true,
                (physical.flags & 0x01) != 0);
            if (applied.distinct_key_delta != 1) {
                corrupted_file(path, index.root_page_number,
                               "A new MSysObjects row did not add one distinct system-index key");
            }

            for (const auto& update : applied.pages) {
                if (!std::binary_search(applied.appended_pages.begin(),
                                        applied.appended_pages.end(),
                                        update.page_number)) {
                    page_updates.insert_or_assign(update.page_number, update.bytes);
                }
            }
            for (const auto page_number : applied.appended_pages) {
                if (page_number != next_new_system_page_number) {
                    corrupted_file(path, page_number,
                                   "MSysObjects system index pages were not allocated consecutively");
                }
                const auto image = std::find_if(applied.pages.begin(), applied.pages.end(),
                                                [&](const auto& update) {
                                                    return update.page_number == page_number;
                                                });
                if (image == applied.pages.end()) {
                    corrupted_file(path, page_number,
                                   "MSysObjects system index allocation has no page image");
                }
                appended_system_pages.emplace_back(page_number, image->bytes);
                ++next_new_system_page_number;
            }
            for (const auto page_number : applied.appended_pages) {
                add_system_owned_page(path,
                                      file,
                                      physical.owned_pages,
                                      page_updates,
                                      appended_system_pages,
                                      next_new_system_page_number,
                                      page_number);
            }
            return applied.distinct_key_delta;
        };

        const auto parent_name_delta = insert_system_index_entry(
            parent_name_index,
            encode_parent_name_index_key(*parent->id, table.name(), *name_column));
        const auto id_delta = insert_system_index_entry(
            id_index,
            encode_int32_index_key(static_cast<std::int32_t>(table_definition_page_number)));

        auto updated_system_definition = file.read_page(2);
        write_u32(updated_system_definition, 16, system_definition.row_count + 1);
        for (const auto [physical_index_number, distinct_key_delta] :
             {std::pair{parent_name_index.physical_index_number, parent_name_delta},
              std::pair{id_index.physical_index_number, id_delta}}) {
            const auto& physical = system_definition.physical_indexes[physical_index_number];
            if (distinct_key_delta < 0 ||
                static_cast<std::uint64_t>(physical.unique_entry_count) +
                        static_cast<std::uint64_t>(distinct_key_delta) >
                    std::numeric_limits<std::uint32_t>::max()) {
                unsupported_operation(path, "MSysObjects system index entry count is exhausted");
            }
            const std::uint64_t count_offset = table_definition_header_size +
                                               physical_index_number * 12 + 4;
            write_u32(updated_system_definition,
                      count_offset,
                      physical.unique_entry_count + static_cast<std::uint32_t>(distinct_key_delta));
        }
        page_updates.insert_or_assign(2, std::move(updated_system_definition));

        table_definition_pages = build_table_definition_pages(path,
                                                              static_cast<std::uint32_t>(file.format().page_size),
                                                              static_cast<std::uint32_t>(usage_map_page_number),
                                                              static_cast<std::uint32_t>(first_continuation_page_number),
                                                              index_root_pages,
                                                              table);
        usage_map_page = build_usage_map_page(path,
                                              file.format().page_size,
                                              index_root_pages,
                                              table);
        std::vector<std::uint64_t> allocated_pages{table_definition_page_number,
                                                   usage_map_page_number};
        for (std::uint64_t page = first_continuation_page_number;
             page < first_continuation_page_number + table_definition_pages.size() - 1; ++page) {
            allocated_pages.push_back(page);
        }
        allocated_pages.insert(allocated_pages.end(), index_root_pages.begin(), index_root_pages.end());
        if (appended_system_catalog_page) {
            allocated_pages.push_back(appended_system_catalog_page->first);
        }
        for (const auto& system_page : appended_system_pages) {
            allocated_pages.push_back(system_page.first);
        }
        global_bitmap_pages = mark_global_pages_allocated(file, global_updates, allocated_pages);
    }

    // Re-read the codec from a fresh handle: the staging PageFile above is already closed.
    const PageFile codec_source = PageFile::open(path);
    PageFileWriter writer = PageFileWriter::open(path, undo, codec_source.page_codec());
    if (writer.page_count() != expected_page_count) {
        throw DatabaseError(DatabaseErrorCode::io_error,
                            "Database page count changed while creating a table",
                            path);
    }
    for (std::size_t position = 0; position < table_definition_pages.size(); ++position) {
        const std::uint64_t expected = table_definition_page_number + position;
        if (writer.append_page(table_definition_pages[position]) != expected) {
            throw DatabaseError(DatabaseErrorCode::io_error,
                                "Jet4 table definition pages were appended at unexpected page numbers",
                                path);
        }
    }
    if (writer.append_page(usage_map_page) != usage_map_page_number) {
        throw DatabaseError(DatabaseErrorCode::io_error,
                            "Jet4 table pages were appended at unexpected page numbers",
                            path);
    }
    for (const std::uint32_t root_page_number : index_root_pages) {
        if (writer.append_page(build_index_leaf_page(
                static_cast<std::uint32_t>(writer.format().page_size),
                static_cast<std::uint32_t>(table_definition_page_number))) != root_page_number) {
            throw DatabaseError(DatabaseErrorCode::io_error,
                                "Jet4 index root pages were appended at unexpected page numbers",
                                path);
        }
    }
    if (appended_system_catalog_page &&
        writer.append_page(appended_system_catalog_page->second) != appended_system_catalog_page->first) {
        throw DatabaseError(DatabaseErrorCode::io_error,
                            "MSysObjects data page was appended at an unexpected page number",
                            path,
                            appended_system_catalog_page->first);
    }
    for (const auto& system_page : appended_system_pages) {
        if (writer.append_page(system_page.second) != system_page.first) {
            throw DatabaseError(DatabaseErrorCode::io_error,
                                "MSysObjects auxiliary page was appended at an unexpected page number",
                                path,
                                system_page.first);
        }
    }
    append_usage_bitmap_pages(writer, global_updates, global_bitmap_pages);
    for (const auto& update : global_updates) {
        if (update.first < expected_page_count) {
            writer.write_page(update.first, update.second);
        }
    }
    for (const auto& update : page_updates) {
        writer.write_page(update.first, update.second);
    }
    writer.flush();
}

}

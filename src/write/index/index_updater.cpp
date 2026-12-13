#include "catalog/row_reader.hpp"
#include "catalog/table_definition.hpp"
#include "index/index_cursor.hpp"
#include "page/page_writer.hpp"
#include "util/little_endian.hpp"
#include "write/index/encode_key.hpp"
#include "write/index/index_updater.hpp"
#include "write/jet4_global_usage_map.hpp"
#include "write/jet4_index_entry.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/row/data_pages.hpp"
#include "write/row/errors.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace rea_jackcess::detail {

bool is_primary_index(const TableDefinition& definition, std::size_t physical_index) {
    return std::any_of(definition.indexes.begin(), definition.indexes.end(), [&](const auto& index) {
        return index.index_data_number == physical_index && index.type == primary_index_type;
    });
}

static bool ignores_index_key(const PhysicalIndexDefinition& index, const EncodedIndexKey& key) {
    return (index.flags & index_ignore_nulls_flag) != 0 && key.null_count == index.columns.size();
}

bool includes_new_index_key(const PageFile& file, const std::string& table_name,
                           const PhysicalIndexDefinition& index, bool primary,
                           const EncodedIndexKey& key) {
    if (ignores_index_key(index, key)) {
        return false;
    }
    if ((primary || (index.flags & index_required_flag) != 0) && key.null_count != 0) {
        unsupported_table_write(file, table_name, "NULL violates a required or primary index");
    }
    return true;
}

// Removes the entry that the old row produced and, when new_values is present, inserts the
// entry for the updated row. The entry always points at the logical RowId, so a row that
// moves into an overflow page keeps the same index entry location.
void maintain_index_key_change(const PageFile& file,
                               const ReadableTableSchema& table,
                               const TableDefinition& definition,
                               Jet4IndexPageUpdates& updates,
                               const EncodedTableRow& old_row,
                               RowId row_id,
                               const std::vector<Value>* new_values) {
    std::set<std::uint64_t> freed_pages;
    for (std::size_t physical_index = 0;
         physical_index < definition.physical_indexes.size();
         ++physical_index) {
        const auto& physical = definition.physical_indexes[physical_index];
        const bool primary = is_primary_index(definition, physical_index);
        auto old_key = encode_row_index_key(file, table, definition, physical, old_row.columns, &old_row);
        auto new_key = new_values == nullptr ? EncodedIndexKey{} :
            encode_row_index_key(file, table, definition, physical, *new_values);
        const bool remove_old = !ignores_index_key(physical, old_key);
        const bool insert_new = new_values != nullptr &&
            includes_new_index_key(file, table.name, physical, primary, new_key);
        if ((!remove_old && !insert_new) || (remove_old && insert_new && new_key.bytes == old_key.bytes)) {
            continue;
        }
        const auto row_page = static_cast<std::uint32_t>(row_id.page_number);
        const auto row_number = static_cast<std::uint8_t>(row_id.row_number);
        std::vector<Jet4IndexEntry> removals;
        std::vector<Jet4IndexEntry> insertions;
        if (remove_old) {
            removals.push_back({std::move(old_key.bytes), row_page, row_number});
        }
        if (insert_new) {
            insertions.push_back({std::move(new_key.bytes), row_page, row_number, 0,
                                  new_key.null_count == physical.columns.size()});
        }
        // Update and delete cannot append index pages, so a full leaf is rejected instead of
        // split; insertion through add_row/add_rows does split.
        auto applied = apply_jet4_index_changes(file,
                                                table.name,
                                                table.definition_page_number,
                                                physical.root_page_number,
                                                file.page_count(),
                                                removals,
                                                insertions,
                                                false,
                                                primary || (physical.flags & index_unique_flag) != 0);
        for (auto& page : applied.pages) {
            updates.pages[page.page_number] = std::move(page.bytes);
        }
        updates.count_deltas[physical_index] += applied.distinct_key_delta;
        if (!applied.freed_pages.empty()) {
            // Pages removed by leaf/node merging or root collapse leave the index owned-page map
            // and become free again globally, so later allocations can reuse them.
            const std::set<std::uint64_t> freed(applied.freed_pages.begin(),
                                                applied.freed_pages.end());
            update_usage_map_row(file,
                                 table.name,
                                 updates.pages,
                                 physical.owned_pages,
                                 {},
                                 freed,
                                 false);
            freed_pages.insert(freed.begin(), freed.end());
        }
    }

    if (!freed_pages.empty()) {
        // Page 1 is read once here: applying two separate releases would drop the first one.
        mark_global_pages_free(
            file, updates.pages, std::vector<std::uint64_t>(freed_pages.begin(), freed_pages.end()));
    }
}

// Applies the distinct-key count changes to the 12-byte blocks in the table definition.
void apply_index_count_deltas(const PageFile& file,
                              const std::string& table_name,
                              std::uint64_t definition_page_number,
                              const TableDefinition& definition,
                              const Jet4IndexPageUpdates& updates,
                              std::map<std::uint64_t, std::vector<std::uint8_t>>& pages) {
    if (std::none_of(updates.count_deltas.begin(),
                     updates.count_deltas.end(),
                     [](const auto& entry) { return entry.second != 0; })) {
        return;
    }
    auto& definition_page = mutable_page(pages, file, definition_page_number);
    for (const auto& entry : updates.count_deltas) {
        if (entry.second == 0 || entry.first >= definition.physical_indexes.size()) {
            continue;
        }
        const std::int64_t next =
            static_cast<std::int64_t>(definition.physical_indexes[entry.first].unique_entry_count) +
            entry.second;
        if (next < 0) {
            throw_table_error(DatabaseErrorCode::corrupted_file,
                              file,
                              table_name,
                              "Index entry count would become negative",
                              definition_page_number);
        }
        write_u32(definition_page,
                  63 + entry.first * 12 + 4,
                  static_cast<std::uint32_t>(next));
    }
}

}  // namespace rea_jackcess::detail

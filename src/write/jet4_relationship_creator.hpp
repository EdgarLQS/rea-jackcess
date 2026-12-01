#pragma once

#include "../catalog/table_catalog.hpp"
#include "../page/page_file.hpp"

#include "jet4_row_writer.hpp"
#include "rea_jackcess/database.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rea_jackcess::detail {

// A relationship to create, resolved from the public RelationshipBuilder.
struct RelationshipDefinition {
    std::string name;                 // Relationship name.
    std::string from_table;           // Parent (referenced) table.
    std::string to_table;             // Child (referencing) table.
    // Parent column first, child column second, in mapping order.
    std::vector<std::pair<std::string, std::string>> columns;
    bool referential_integrity = true; // Enforce referential integrity.
    bool cascade_updates = false;      // Cascade updates to child rows.
    bool cascade_deletes = false;      // Cascade deletes to child rows.
    bool cascade_null_on_delete = false; // Null the child FK on parent delete.
    RelationshipJoinType join_type = RelationshipJoinType::inner; // Join type.
};

// A rewritten table definition: the first page, its continuation chain in stream order, and the
// continuation pages appended past the current end of the file.
struct DefinitionWrite {
    std::vector<std::pair<std::uint64_t, std::vector<std::uint8_t>>> pages; // Page overwrites (page, bytes).
    std::vector<std::uint64_t> new_pages;   // Continuation pages allocated past the file end.
    std::uint64_t next_free_page = 0;       // First page number that may be appended next.
};

// Builds the pages of a definition with one more logical index, repacking the whole logical
// stream so definitions that already span pages can grow again. A null physical index only adds
// a logical alias. `next_free_page` is the first page number that may be appended.
DefinitionWrite definition_with_added_jet4_index(const PageFile& file,
                                                const ReadableTableSchema& table,
                                                const TableDefinition& definition,
                                                const LogicalIndexDefinition& index,
                                                const PhysicalIndexDefinition* physical,
                                                std::uint64_t next_free_page);

// Where an appended column lands in the repacked definition and its fixed/variable storage.
struct Jet4ColumnPlacement {
    std::uint16_t column_number = 0;        // 0-based column number (the current column count).
    std::uint16_t column_id = 0;            // New column id (max existing id + 1).
    std::uint16_t fixed_data_offset = 0;    // Offset in the fixed data area (0 for variable columns).
    std::uint16_t variable_table_index = 0; // Variable-table slot (0 for fixed columns).
    std::uint16_t length = 1;               // Declared storage length in bytes.
    std::uint8_t type_code = 0;             // Stored Jet type code.
    std::uint8_t flags = 0;                 // 0x01 fixed, 0x02 variable, 0x04 AutoNumber.
    std::uint8_t precision = 0;             // NUMERIC precision (0 otherwise).
    std::uint8_t scale = 0;                 // NUMERIC scale (0 otherwise).
    std::optional<Jet4TextSortOrder> text_sort_order; // TEXT/MEMO collation.
    // For MEMO/OLE: the two usage-map rows (owned pages, free space) appended to the definition.
    struct LongValueUsageMap {
        std::uint8_t owned_row_number = 0;     // Row of the column's LVAL owned-page map.
        std::uint32_t owned_page_number = 0;   // Page holding that row.
        std::uint8_t free_row_number = 0;      // Row of the column's LVAL free-space map.
        std::uint32_t free_page_number = 0;    // Page holding that row.
    };
    std::optional<LongValueUsageMap> long_value_usage_map;
};

// Builds the pages of a definition with one appended column. The new column block and its name are
// inserted at the end of the column block; existing rows are not rewritten. A long-value column is
// rejected because it would also need usage-map rows this slice does not allocate.
DefinitionWrite definition_with_added_jet4_column(const PageFile& file,
                                                  const ReadableTableSchema& table,
                                                  const TableDefinition& definition,
                                                  const Jet4ColumnPlacement& placement,
                                                  const std::string& name,
                                                  std::uint64_t next_free_page);

// Merges a definition write into staged pages and registers appended pages in the global map.
void stage_definition_write(const PageFile& file, Jet4StagedPages& staged, DefinitionWrite write);

// Returns the catalog positions of tables whose index definitions changed.
std::vector<std::size_t> create_jet4_relationship(Jet4WriteContext& context,
                                                  const RelationshipDefinition& definition);

}

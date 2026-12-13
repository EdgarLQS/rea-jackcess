#include "write/constraint/foreign_keys.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/row/remove.hpp"
#include "write/row/update.hpp"

#include <cstdint>
#include <stdexcept>
#include <vector>

namespace rea_jackcess::detail {

void update_jet4_catalog_properties(Jet4WriteContext& context, std::size_t table_index,
                                    RowId row_id, const std::vector<std::uint8_t>& bytes) {
    const auto& table = context.schema.tables.at(table_index);
    if (table.is_user_table || table.definition_page_number != 2) {
        throw std::invalid_argument("Expected the MSysObjects catalog");
    }
    CascadeSeed seed;
    update_jet4_row_impl(context, table_index, row_id, {}, seed, &bytes);
}

void update_jet4_row(Jet4WriteContext& context,
                     std::size_t table_index,
                     RowId row_id,
                     const std::vector<Value>& values) {
    CascadeSeed seed;
    update_jet4_row_impl(context, table_index, row_id, values, seed);
    if (!seed.captured) {
        return;
    }
    cascade_parent_dependents(context, table_index, seed.values, &values);
}

void delete_jet4_row(Jet4WriteContext& context, std::size_t table_index, RowId row_id) {
    CascadeSeed seed;
    delete_jet4_row_impl(context, table_index, row_id, seed);
    if (!seed.captured) {
        return;
    }
    cascade_parent_dependents(context, table_index, seed.values, nullptr);
}

}  // namespace rea_jackcess::detail

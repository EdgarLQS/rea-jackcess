#pragma once

#include "write/row/write_types.hpp"

namespace rea_jackcess::detail {

/// Removes the logical row and records old values in seed for later cascades.
void delete_jet4_row_impl(Jet4WriteContext& context,
                          std::size_t table_index,
                          RowId row_id,
                          CascadeSeed& seed);

}  // namespace rea_jackcess::detail

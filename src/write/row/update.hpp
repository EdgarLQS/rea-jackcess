#pragma once

#include "write/row/write_types.hpp"

namespace rea_jackcess::detail {

/// Replaces the logical row, capturing old values in seed for later cascades.
/// property_bytes supplies catalog data. allow_complex permits internal complex-key updates.
void update_jet4_row_impl(Jet4WriteContext& context,
                          std::size_t table_index,
                          RowId row_id,
                          const std::vector<Value>& values,
                          CascadeSeed& seed,
                          const std::vector<std::uint8_t>* property_bytes = nullptr,
                          bool allow_complex = false);

}  // namespace rea_jackcess::detail

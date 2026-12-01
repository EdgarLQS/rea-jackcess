#pragma once

#include "rea_jackcess/database_file.hpp"

#include <cstddef>
#include <cstdint>

namespace rea_jackcess::detail {

// A read-only view of an embedded empty-database template.
struct Jet4TemplateView {
    const std::uint8_t* data; // Template bytes (statically owned).
    std::size_t size;         // Template length in bytes.
};

// Returns the embedded empty-database template for `format` (v2000/v2003 Jet4, v2007/v2010/v2016/
// v2019 ACE), used to seed a new file. Returns a null view for a format with no template.
Jet4TemplateView jet4_template(DatabaseFormat format) noexcept;

}

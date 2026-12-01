#include "rea_jackcess/page_codec.hpp"

#include <stdexcept>

namespace rea_jackcess {

void PageCodec::encode_page(std::uint8_t* /*page*/, std::size_t /*size*/,
                            std::uint64_t /*page_number*/) {
    throw std::logic_error("This page codec is read-only and cannot encode pages");
}

}  // namespace rea_jackcess

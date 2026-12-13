#pragma once

#include <stdexcept>
#include <string>

namespace rea_jackcess::test {

inline void check(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

}  // namespace rea_jackcess::test

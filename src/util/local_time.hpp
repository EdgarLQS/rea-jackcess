#pragma once

#include <ctime>
#include <stdexcept>
#include <string>

namespace rea_jackcess::detail {

/// Returns the local date and time in minute-resolution ISO 8601 format.
/// Throws std::runtime_error when the system clock cannot be converted.
inline std::string current_iso8601() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    const bool valid = localtime_s(&local, &now) == 0;
#else
    const bool valid = localtime_r(&now, &local) != nullptr;
#endif
    char buffer[32];
    if (!valid || !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M", &local)) {
        throw std::runtime_error("Cannot format local date and time");
    }
    return buffer;
}

}  // namespace rea_jackcess::detail

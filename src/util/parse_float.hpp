#pragma once

#include <charconv>

#if defined(__APPLE__)
#include <cerrno>
#include <cmath>
#include <string>
#include <type_traits>
#include <xlocale.h>
#endif

namespace rea_jackcess::detail {

/// Parses a decimal prefix in [first, last) without changing the process locale.
/// On success stores the result in value and returns the first unconsumed byte.
/// On invalid input or range error leaves value unchanged and returns the error code.
template<class Float>
std::from_chars_result parse_float(const char* first, const char* last, Float& value) {
#if defined(__APPLE__)
    // Apple libc++ lacks floating-point from_chars on some supported SDKs.
    // Restrict the C parser to decimal syntax (no leading space, plus or hex).
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    const char* p = first;
    if (p != last && *p == '-') ++p;
    const auto start = p;
    while (p != last && digit(*p)) ++p;
    bool digits = p != start;
    if (p != last && *p == '.') {
        const auto fraction = ++p;
        while (p != last && digit(*p)) ++p;
        digits = digits || p != fraction;
    }
    if (!digits) return {first, std::errc::invalid_argument};
    if (p != last && (*p == 'e' || *p == 'E')) {
        const auto exponent = p++;
        if (p != last && (*p == '+' || *p == '-')) ++p;
        if (p == last || !digit(*p)) p = exponent;
        else while (p != last && digit(*p)) ++p;
    }
    const std::string token(first, p);
    const auto locale = newlocale(LC_NUMERIC_MASK, "C", nullptr);
    if (!locale) return {first, std::errc::not_enough_memory};
    errno = 0;
    Float result;
    if constexpr (std::is_same_v<Float, float>) {
        result = strtof_l(token.c_str(), nullptr, locale);
    } else {
        result = strtod_l(token.c_str(), nullptr, locale);
    }
    const bool out_of_range = !std::isfinite(result) || (errno == ERANGE && result == 0);
    freelocale(locale);
    if (out_of_range) return {p, std::errc::result_out_of_range};
    value = result;
    return {p, {}};
#else
    // Some implementations assign infinity on overflow. Commit only successful parses.
    Float parsed{};
    const auto result = std::from_chars(first, last, parsed, std::chars_format::general);
    if (result.ec == std::errc{}) value = parsed;
    return result;
#endif
}

}  // namespace rea_jackcess::detail

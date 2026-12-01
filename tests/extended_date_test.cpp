// Round-trips ACE EXT_DATE_TIME encoding against the existing decoder, and the Access date serial.

#include "value/jet4_value.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using rea_jackcess::detail::decode_extended_date_time;
using rea_jackcess::detail::encode_extended_date_time;
using rea_jackcess::detail::encode_short_date_time_serial;

int failures = 0;
void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}
}  // namespace

int main() {
    // The encoded cell decodes back to the same instant, per the decoder's formatting.
    {
        const auto bytes = encode_extended_date_time("2020-05-06T07:08:09.1234567");
        check(bytes.size() == 42, "EXT_DATE_TIME must be 42 bytes");
        const auto text = decode_extended_date_time(bytes);
        check(text && text->rfind("2020-05-06T07:08:09", 0) == 0, "decoded date does not match the encoded day/time");
        check(text && text->find("1234567") != std::string::npos, "decoded fraction does not match");
    }
    {
        const auto bytes = encode_extended_date_time("0001-01-01T00:00");
        const auto text = decode_extended_date_time(bytes);
        check(text && text->rfind("0001-01-01T00:00", 0) == 0, "year-one epoch did not round-trip");
    }
    {
        const auto bytes = encode_extended_date_time("9999-12-31T23:59:59.9999999");
        const auto text = decode_extended_date_time(bytes);
        check(text && text->rfind("9999-12-31T23:59:59", 0) == 0, "far-future date did not round-trip");
    }
    // The SHORT_DATE_TIME serial: 1899-12-30 is day 0, 1900-01-01 is day 2.
    check(std::abs(encode_short_date_time_serial("1899-12-30T00:00") - 0.0) < 1e-9,
          "1899-12-30 should be serial 0");
    check(std::abs(encode_short_date_time_serial("1900-01-01T00:00") - 2.0) < 1e-9,
          "1900-01-01 should be serial 2");
    check(std::abs(encode_short_date_time_serial("1900-01-01T12:00") - 2.5) < 1e-9,
          "noon should be serial + 0.5");
    // Malformed input is rejected.
    bool threw = false;
    try {
        (void)encode_extended_date_time("2020-13-01T00:00");
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "an out-of-range month should be rejected");

    if (failures != 0) {
        std::cerr << failures << " extended-date check(s) failed\n";
        return 1;
    }
    std::cout << "extended date tests passed\n";
    return 0;
}

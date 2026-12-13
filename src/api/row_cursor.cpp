#include "database_internal.hpp"
#include "catalog/row_reader.hpp"
#include "index/index_cursor.hpp"
#include "value/value_decode.hpp"
#include "value/text_codec.hpp"
#include "value/unicode_case.hpp"
#include "write/jet4_index_entry.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace rea_jackcess {

using detail::public_data_type;

namespace {

const detail::ColumnDefinition& resolve_index_column(const detail::TableState& state,
                                                     const IndexColumnInfo& indexed) {
    const auto& columns = state.database->schema.tables.at(state.schema_index).definition.columns;
    const auto column = std::find_if(columns.begin(), columns.end(), [&](const auto& candidate) {
        return candidate.column_number == indexed.column_number;
    });
    if (column == columns.end()) {
        throw DatabaseError(DatabaseErrorCode::corrupted_file, "Index references an unknown column",
                            state.database->file.path());
    }
    return *column;
}

struct IndexPrefixPart {
    const detail::ColumnDefinition* column;
    bool descending;
    std::vector<std::uint8_t> key;
};

std::uint8_t ascii_lower(std::uint8_t character) {
    return character >= 'A' && character <= 'Z'
               ? static_cast<std::uint8_t>(character + ('a' - 'A'))
               : character;
}

bool column_names_equal(std::string_view left, std::string_view right) {
    return left.size() == right.size() &&
           std::equal(left.begin(), left.end(), right.begin(), [](char lhs, char rhs) {
               return ascii_lower(static_cast<std::uint8_t>(lhs)) ==
                      ascii_lower(static_cast<std::uint8_t>(rhs));
           });
}

bool values_equal(const Value& left, const Value& right) {
    if (left.index() != right.index()) {
        return false;
    }
    return std::visit([&](const auto& lhs) {
        using Type = std::decay_t<decltype(lhs)>;
        if constexpr (std::is_same_v<Type, std::monostate>) {
            return true;
        } else if constexpr (std::is_same_v<Type, DecimalValue>) {
            return lhs.text == std::get<Type>(right).text;
        } else if constexpr (std::is_same_v<Type, DateTimeValue>) {
            return lhs.iso8601 == std::get<Type>(right).iso8601;
        } else if constexpr (std::is_same_v<Type, DateOutOfRangeValue>) {
            return lhs.serial == std::get<Type>(right).serial;
        } else if constexpr (std::is_same_v<Type, GuidValue>) {
            return lhs.text == std::get<Type>(right).text;
        } else if constexpr (std::is_same_v<Type, MemoValue>) {
            const auto& rhs = std::get<Type>(right);
            return lhs.text == rhs.text && lhs.raw_bytes == rhs.raw_bytes;
        } else if constexpr (std::is_same_v<Type, BlobValue>) {
            return lhs.bytes == std::get<Type>(right).bytes;
        } else if constexpr (std::is_same_v<Type, UnsupportedValue>) {
            return lhs.description == std::get<Type>(right).description;
        } else if constexpr (std::is_same_v<Type, float> || std::is_same_v<Type, double>) {
            const Type rhs = std::get<Type>(right);
            return (std::isnan(lhs) && std::isnan(rhs)) ||
                   (lhs == rhs && (lhs != 0 || std::signbit(lhs) == std::signbit(rhs)));
        } else {
            return lhs == std::get<Type>(right);
        }
    }, left);
}

bool is_textual(DataType type) {
    return type == DataType::text || type == DataType::memo;
}

bool ascii_case_insensitive_equal(std::string_view left, std::string_view right) {
    return left.size() == right.size() &&
           std::equal(left.begin(), left.end(), right.begin(), [](char lhs, char rhs) {
               return ascii_lower(static_cast<std::uint8_t>(lhs)) ==
                      ascii_lower(static_cast<std::uint8_t>(rhs));
           });
}

template <typename Float>
std::string floating_text(Float value) {
    if (std::isnan(value)) {
        return "NaN";
    }
    if (std::isinf(value)) {
        return std::signbit(value) ? "-Infinity" : "Infinity";
    }
    std::array<char, 128> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                      std::chars_format::general);
    if (result.ec != std::errc{}) {
        throw std::invalid_argument("Could not format floating point value");
    }
    std::string text(buffer.data(), result.ptr);
    const auto exponent = text.find_first_of("eE");
    const auto decimal = text.find('.');
    if (decimal == std::string::npos) {
        text.insert(exponent == std::string::npos ? text.size() : exponent, ".0");
    }
    return text;
}

bool is_java_double_literal(std::string_view text) {
    while (!text.empty() && static_cast<unsigned char>(text.front()) <= 0x20) {
        text.remove_prefix(1);
    }
    while (!text.empty() && static_cast<unsigned char>(text.back()) <= 0x20) {
        text.remove_suffix(1);
    }
    if (text.empty()) {
        return false;
    }

    std::size_t position = 0;
    if (text[position] == '+' || text[position] == '-') {
        ++position;
    }
    const std::string_view signed_value = text.substr(position);
    if (signed_value == "NaN" || signed_value == "Infinity") {
        return true;
    }

    const bool hexadecimal = position + 2 <= text.size() && text[position] == '0' &&
                             (text[position + 1] == 'x' || text[position + 1] == 'X');
    if (hexadecimal) {
        position += 2;
    }

    const auto consume_digits = [&](bool hex) {
        const std::size_t start = position;
        while (position < text.size()) {
            const char character = text[position];
            const bool digit = character >= '0' && character <= '9';
            const bool hex_digit = (character >= 'a' && character <= 'f') ||
                                   (character >= 'A' && character <= 'F');
            if (!digit && !(hex && hex_digit)) {
                break;
            }
            ++position;
        }
        return position != start;
    };

    bool has_digits = consume_digits(hexadecimal);
    if (position < text.size() && text[position] == '.') {
        ++position;
        has_digits = consume_digits(hexadecimal) || has_digits;
    }
    if (!has_digits) {
        return false;
    }

    const char exponent_marker = hexadecimal ? 'p' : 'e';
    const char alternate_exponent_marker = hexadecimal ? 'P' : 'E';
    const bool has_exponent = position < text.size() &&
                              (text[position] == exponent_marker ||
                               text[position] == alternate_exponent_marker);
    if (hexadecimal && !has_exponent) {
        return false;
    }
    if (has_exponent) {
        ++position;
        if (position < text.size() && (text[position] == '+' || text[position] == '-')) {
            ++position;
        }
        if (!consume_digits(false)) {
            return false;
        }
    }

    if (position < text.size() &&
        (text[position] == 'f' || text[position] == 'F' || text[position] == 'd' ||
         text[position] == 'D')) {
        ++position;
    }
    return position == text.size();
}

double parse_double_text(const std::string& text) {
    if (!is_java_double_literal(text)) {
        throw std::invalid_argument("Value cannot be converted to a number");
    }
    std::size_t start = 0;
    while (start < text.size() && static_cast<unsigned char>(text[start]) <= 0x20) {
        ++start;
    }
    std::size_t end_position = text.size();
    while (end_position > start && static_cast<unsigned char>(text[end_position - 1]) <= 0x20) {
        --end_position;
    }
    std::string normalized = text.substr(start, end_position - start);
    if (!normalized.empty() && (normalized.back() == 'f' || normalized.back() == 'F' ||
                                normalized.back() == 'd' || normalized.back() == 'D')) {
        normalized.pop_back();
    }
    char* end = nullptr;
    const double value = std::strtod(normalized.c_str(), &end);
    if (end == normalized.c_str() || *end != '\0') {
        throw std::invalid_argument("Value cannot be converted to a number");
    }
    return value;
}

std::optional<std::string> value_as_text(const Value& value) {
    return std::visit([](const auto& item) -> std::optional<std::string> {
        using Type = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<Type, std::monostate>) {
            return std::nullopt;
        } else if constexpr (std::is_same_v<Type, bool>) {
            return item ? "true" : "false";
        } else if constexpr (std::is_same_v<Type, std::int8_t> ||
                             std::is_same_v<Type, std::int16_t> ||
                             std::is_same_v<Type, std::int32_t> ||
                             std::is_same_v<Type, std::int64_t>) {
            return std::to_string(item);
        } else if constexpr (std::is_same_v<Type, float> || std::is_same_v<Type, double>) {
            return floating_text(item);
        } else if constexpr (std::is_same_v<Type, std::string>) {
            return item;
        } else if constexpr (std::is_same_v<Type, DecimalValue>) {
            return item.text;
        } else if constexpr (std::is_same_v<Type, DateTimeValue>) {
            return item.iso8601;
        } else if constexpr (std::is_same_v<Type, DateOutOfRangeValue>) {
            return floating_text(item.serial);
        } else if constexpr (std::is_same_v<Type, GuidValue>) {
            return item.text;
        } else if constexpr (std::is_same_v<Type, MemoValue>) {
            return item.text;
        } else if constexpr (std::is_same_v<Type, UnsupportedValue>) {
            return item.description;
        } else {
            return std::nullopt;
        }
    }, value);
}

std::optional<double> value_as_number(const Value& value) {
    return std::visit([](const auto& item) -> std::optional<double> {
        using Type = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<Type, bool>) {
            return item ? -1.0 : 0.0;
        } else if constexpr (std::is_same_v<Type, std::int8_t> ||
                             std::is_same_v<Type, std::int16_t> ||
                             std::is_same_v<Type, std::int32_t> ||
                             std::is_same_v<Type, std::int64_t> ||
                             std::is_same_v<Type, float> || std::is_same_v<Type, double>) {
            return static_cast<double>(item);
        } else if constexpr (std::is_same_v<Type, DecimalValue>) {
            return parse_double_text(item.text);
        } else if constexpr (std::is_same_v<Type, std::string>) {
            return parse_double_text(item);
        } else if constexpr (std::is_same_v<Type, DateOutOfRangeValue>) {
            return item.serial;
        } else {
            return std::nullopt;
        }
    }, value);
}

std::int64_t java_long_value(double value) {
    if (std::isnan(value)) {
        return 0;
    }
    if (value >= 9223372036854775808.0) {
        return std::numeric_limits<std::int64_t>::max();
    }
    if (value <= -9223372036854775808.0) {
        return std::numeric_limits<std::int64_t>::min();
    }
    return static_cast<std::int64_t>(value);
}

std::optional<std::int64_t> value_as_integer(const Value& value) {
    return std::visit([](const auto& item) -> std::optional<std::int64_t> {
        using Type = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<Type, bool>) {
            return item ? -1 : 0;
        } else if constexpr (std::is_same_v<Type, std::int8_t> ||
                             std::is_same_v<Type, std::int16_t> ||
                             std::is_same_v<Type, std::int32_t> ||
                             std::is_same_v<Type, std::int64_t>) {
            return static_cast<std::int64_t>(item);
        } else if constexpr (std::is_same_v<Type, float> || std::is_same_v<Type, double>) {
            return java_long_value(static_cast<double>(item));
        } else if constexpr (std::is_same_v<Type, DecimalValue>) {
            return java_long_value(parse_double_text(item.text));
        } else if constexpr (std::is_same_v<Type, std::string>) {
            return java_long_value(parse_double_text(item));
        } else if constexpr (std::is_same_v<Type, DateOutOfRangeValue>) {
            return java_long_value(item.serial);
        } else {
            return std::nullopt;
        }
    }, value);
}

std::int8_t narrow_int8(std::int64_t value) {
    const auto bits = static_cast<std::uint8_t>(value);
    return bits <= 0x7f ? static_cast<std::int8_t>(bits)
                        : static_cast<std::int8_t>(static_cast<std::int16_t>(bits) - 0x100);
}

std::int16_t narrow_int16(std::int64_t value) {
    const auto bits = static_cast<std::uint16_t>(value);
    return bits <= 0x7fff ? static_cast<std::int16_t>(bits)
                          : static_cast<std::int16_t>(static_cast<std::int32_t>(bits) - 0x10000);
}

std::int32_t narrow_int32(std::int64_t value) {
    const auto bits = static_cast<std::uint32_t>(value);
    return bits <= 0x7fffffffU ? static_cast<std::int32_t>(bits)
                               : static_cast<std::int32_t>(static_cast<std::int64_t>(bits) -
                                                           0x100000000LL);
}

std::optional<Value> java_serialized_string(std::string_view value) {
    // ColumnImpl.toByteArray serializes non-byte BINARY values with ObjectOutputStream.
    std::u16string utf16;
    try {
        utf16 = detail::utf8_to_utf16(value, std::numeric_limits<std::size_t>::max(),
                                      "Serialized string is too large");
    } catch (const std::invalid_argument&) {
        return std::nullopt;
    }

    if (utf16.size() > std::numeric_limits<std::size_t>::max() / 3) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> modified_utf8;
    modified_utf8.reserve(utf16.size() * 3);
    for (const char16_t unit : utf16) {
        const auto code_unit = static_cast<std::uint16_t>(unit);
        if (code_unit != 0 && code_unit <= 0x7f) {
            modified_utf8.push_back(static_cast<std::uint8_t>(code_unit));
        } else if (code_unit <= 0x07ff) {
            modified_utf8.push_back(static_cast<std::uint8_t>(0xc0 | (code_unit >> 6)));
            modified_utf8.push_back(static_cast<std::uint8_t>(0x80 | (code_unit & 0x3f)));
        } else {
            modified_utf8.push_back(static_cast<std::uint8_t>(0xe0 | (code_unit >> 12)));
            modified_utf8.push_back(static_cast<std::uint8_t>(0x80 | ((code_unit >> 6) & 0x3f)));
            modified_utf8.push_back(static_cast<std::uint8_t>(0x80 | (code_unit & 0x3f)));
        }
    }

    std::vector<std::uint8_t> serialized{0xac, 0xed, 0x00, 0x05};
    if (modified_utf8.size() <= std::numeric_limits<std::uint16_t>::max()) {
        serialized.push_back(0x74); // TC_STRING
        serialized.push_back(static_cast<std::uint8_t>(modified_utf8.size() >> 8));
        serialized.push_back(static_cast<std::uint8_t>(modified_utf8.size() & 0xff));
    } else {
        serialized.push_back(0x7c); // TC_LONGSTRING
        const auto length = static_cast<std::uint64_t>(modified_utf8.size());
        for (int shift = 56; shift >= 0; shift -= 8) {
            serialized.push_back(static_cast<std::uint8_t>((length >> shift) & 0xff));
        }
    }
    serialized.insert(serialized.end(), modified_utf8.begin(), modified_utf8.end());
    return BlobValue{std::move(serialized)};
}

std::optional<Value> value_as_internal(DataType type, const Value& value) {
    if (type == DataType::boolean) {
        if (const auto* boolean = std::get_if<bool>(&value)) {
            return *boolean;
        }
        if (const auto* number = std::get_if<std::int8_t>(&value)) {
            return *number != 0;
        }
        if (const auto* number = std::get_if<std::int16_t>(&value)) {
            return *number != 0;
        }
        if (const auto* number = std::get_if<std::int32_t>(&value)) {
            return *number != 0;
        }
        if (const auto* number = std::get_if<std::int64_t>(&value)) {
            return *number != 0;
        }
        if (const auto* number = std::get_if<float>(&value)) {
            return *number != 0.0f;
        }
        if (const auto* number = std::get_if<double>(&value)) {
            return *number != 0.0;
        }
        if (const auto* decimal = std::get_if<DecimalValue>(&value)) {
            return std::any_of(decimal->text.begin(), decimal->text.end(), [](char character) {
                return character >= '1' && character <= '9';
            });
        }
        if (const auto text = value_as_text(value)) {
            return ascii_case_insensitive_equal(*text, "true");
        }
        return std::nullopt;
    }
    if (type == DataType::byte || type == DataType::int16 || type == DataType::int32 ||
        type == DataType::int64) {
        const auto number = value_as_integer(value);
        if (!number) {
            return std::nullopt;
        }
        if (type == DataType::byte) {
            return narrow_int8(*number);
        }
        if (type == DataType::int16) {
            return narrow_int16(*number);
        }
        if (type == DataType::int32) {
            return narrow_int32(*number);
        }
        return *number;
    }
    if (type == DataType::float32 || type == DataType::float64) {
        const auto number = value_as_number(value);
        if (!number) {
            return std::nullopt;
        }
        if (type == DataType::float32) {
            return static_cast<float>(*number);
        }
        return *number;
    }
    if (type == DataType::short_date_time) {
        std::optional<double> serial;
        if (const auto* date = std::get_if<DateTimeValue>(&value)) {
            serial = detail::jet4_date_serial(date->iso8601);
        } else if (const auto* text = std::get_if<std::string>(&value)) {
            serial = detail::jet4_date_serial(*text);
        }
        if (serial) {
            return Value{*serial};
        }
        return std::nullopt;
    }
    if (type == DataType::text || type == DataType::memo || type == DataType::guid) {
        const auto text = value_as_text(value);
        if (!text) {
            return std::nullopt;
        }
        return *text;
    }
    if (type == DataType::binary) {
        if (const auto* blob = std::get_if<BlobValue>(&value)) {
            return *blob;
        }
        if (const auto* text = std::get_if<std::string>(&value)) {
            return java_serialized_string(*text);
        }
    }
    return std::nullopt;
}

struct DecimalKey {
    std::string unscaled;
    std::int64_t scale;

    bool operator==(const DecimalKey& other) const {
        return unscaled == other.unscaled && scale == other.scale;
    }
};

DecimalKey parse_decimal_key(const std::string& text) {
    std::size_t position = 0;
    bool negative = false;
    if (position < text.size() && (text[position] == '+' || text[position] == '-')) {
        negative = text[position] == '-';
        ++position;
    }

    std::string digits;
    std::size_t fractional_digits = 0;
    bool saw_digit = false;
    while (position < text.size() && text[position] >= '0' && text[position] <= '9') {
        digits.push_back(text[position++]);
        saw_digit = true;
    }
    if (position < text.size() && text[position] == '.') {
        ++position;
        while (position < text.size() && text[position] >= '0' && text[position] <= '9') {
            digits.push_back(text[position++]);
            ++fractional_digits;
            saw_digit = true;
        }
    }
    if (!saw_digit) {
        throw std::invalid_argument("Value cannot be converted to a decimal number");
    }

    std::int64_t exponent = 0;
    if (position < text.size() && (text[position] == 'e' || text[position] == 'E')) {
        ++position;
        bool exponent_negative = false;
        if (position < text.size() && (text[position] == '+' || text[position] == '-')) {
            exponent_negative = text[position] == '-';
            ++position;
        }
        const auto exponent_start = position;
        while (position < text.size() && text[position] >= '0' && text[position] <= '9') {
            ++position;
        }
        if (position == exponent_start) {
            throw std::invalid_argument("Value cannot be converted to a decimal number");
        }
        const auto result = std::from_chars(text.data() + exponent_start, text.data() + position,
                                            exponent);
        if (result.ec != std::errc{}) {
            throw std::invalid_argument("Decimal exponent is out of range");
        }
        if (exponent_negative) {
            exponent = -exponent;
        }
    }
    if (position != text.size()) {
        throw std::invalid_argument("Value cannot be converted to a decimal number");
    }

    auto first_nonzero = digits.find_first_not_of('0');
    if (first_nonzero == std::string::npos) {
        digits = "0";
        negative = false;
    } else if (first_nonzero != 0) {
        digits.erase(0, first_nonzero);
    }
    if (negative) {
        digits.insert(digits.begin(), '-');
    }
    const auto scale = static_cast<std::int64_t>(fractional_digits) - exponent;
    return {std::move(digits), scale};
}

std::optional<std::string> value_as_decimal_text(const Value& value) {
    return std::visit([](const auto& item) -> std::optional<std::string> {
        using Type = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<Type, std::monostate>) {
            return std::nullopt;
        } else if constexpr (std::is_same_v<Type, DecimalValue>) {
            return item.text;
        } else if constexpr (std::is_same_v<Type, bool>) {
            return item ? "-1" : "0";
        } else if constexpr (std::is_same_v<Type, std::int8_t> ||
                             std::is_same_v<Type, std::int16_t> ||
                             std::is_same_v<Type, std::int32_t> ||
                             std::is_same_v<Type, std::int64_t>) {
            return floating_text(static_cast<double>(item));
        } else if constexpr (std::is_same_v<Type, float> || std::is_same_v<Type, double>) {
            return floating_text(static_cast<double>(item));
        } else if constexpr (std::is_same_v<Type, std::string>) {
            return item;
        } else if constexpr (std::is_same_v<Type, DateOutOfRangeValue>) {
            return floating_text(item.serial);
        } else {
            return std::nullopt;
        }
    }, value);
}

bool simple_values_match(DataType type, const Value& expected, const Value& actual) {
    if (values_equal(expected, actual)) {
        return true;
    }
    if (std::holds_alternative<std::monostate>(expected) ||
        std::holds_alternative<std::monostate>(actual)) {
        return false;
    }
    if (type == DataType::money || type == DataType::numeric) {
        const auto expected_text = value_as_decimal_text(expected);
        const auto actual_text = value_as_decimal_text(actual);
        return expected_text && actual_text &&
               parse_decimal_key(*expected_text) == parse_decimal_key(*actual_text);
    }
    const auto expected_internal = value_as_internal(type, expected);
    const auto actual_internal = value_as_internal(type, actual);
    return expected_internal && actual_internal && values_equal(*expected_internal, *actual_internal);
}

bool default_values_match(DataType type, const Value& expected, const Value& actual,
                          bool unique_index) {
    if (unique_index && is_textual(type) &&
        !std::holds_alternative<std::monostate>(expected) &&
        !std::holds_alternative<std::monostate>(actual)) {
        const auto expected_text = value_as_text(expected);
        const auto actual_text = value_as_text(actual);
        return expected_text && actual_text &&
               detail::java_string_equals_ignore_case_utf8(*expected_text, *actual_text);
    }
    return simple_values_match(type, expected, actual);
}

}

struct RowCursor::Impl {
    Impl(std::shared_ptr<detail::TableState> table_state,
         std::optional<std::uint32_t> index_root_page_number = std::nullopt,
         bool unique_index = false,
         std::optional<std::vector<std::uint8_t>> start_key = std::nullopt,
         std::optional<std::vector<std::uint8_t>> stop_key = std::nullopt,
         bool reverse = false,
         std::vector<std::uint16_t> projection_columns = {},
         RowFilter row_filter = {})
        : table(std::move(table_state)),
          index_root(index_root_page_number),
          start_key(std::move(start_key)),
          stop_key(std::move(stop_key)),
          unique_index(unique_index),
          reverse(reverse),
          projection(std::move(projection_columns)),
          filter(std::move(row_filter)),
          reader(table->database->file, table_name(), table_definition()) {
        std::lock_guard<std::recursive_mutex> lock(table->database->write_mutex);
        inherited_error_handler = table->error_handler
                                      ? table->error_handler
                                      : table->database->error_handler;
        error_handler = inherited_error_handler;
        if (!index_root && (this->start_key || this->stop_key)) {
            throw std::invalid_argument("Index bounds require an index cursor");
        }
        if (index_root) {
            index_reader = make_index_cursor();
        }
    }

    const std::string& table_name() const {
        return table->database->schema.tables[table->schema_index].name;
    }

    const detail::TableDefinition& table_definition() const {
        return table->database->schema.tables[table->schema_index].definition;
    }

    std::unique_ptr<detail::IndexEntryCursor> make_index_cursor() const {
        const auto& schema_table = table->database->schema.tables[table->schema_index];
        return std::make_unique<detail::IndexEntryCursor>(table->database->file, schema_table.name,
                                                          schema_table.definition_page_number,
                                                          *index_root, start_key, stop_key, reverse);
    }

    // Some encodings, such as an empty BINARY value, can be a prefix of another component, so the
    // leading components are compared after the bounded seek.
    bool matches_prefix(const detail::EncodedTableRow& candidate) const {
        return std::all_of(prefix.begin(), prefix.end(), [&](const IndexPrefixPart& part) {
            return detail::encode_jet4_index_key(*part.column,
                candidate.columns.at(part.column->column_number), part.descending) == part.key;
        });
    }

    std::vector<Value> decode(const detail::EncodedTableRow& candidate) const {
        const auto& definition = table_definition();
        std::vector<Value> values;
        if (projection.empty()) {
            values.reserve(definition.columns.size());
            for (const auto& column : definition.columns) {
                values.push_back(decode_column(candidate, column));
            }
            return values;
        }
        values.reserve(projection.size());
        for (const auto column_number : projection) {
            values.push_back(decode_column(candidate, definition.columns.at(column_number)));
        }
        return values;
    }

    Value decode_column(const detail::EncodedTableRow& candidate,
                       const detail::ColumnDefinition& column) const {
        try {
            return detail::decode_value(table->database->file, table_name(), candidate, column);
        } catch (const std::exception& error) {
            if (!error_handler) {
                throw;
            }
            std::optional<std::vector<std::uint8_t>> column_data;
            if (column.column_number < candidate.columns.size()) {
                column_data = candidate.columns[column.column_number].bytes;
            }
            const auto& public_column = table->database->columns.at(table->schema_index)
                                            .at(column.column_number);
            return error_handler(table_name(), public_column, column_data,
                                 {candidate.page_number, candidate.row_number}, error);
        }
    }

    using ResolvedPattern = std::vector<std::pair<std::uint16_t, const Value*>>;

    ResolvedPattern resolve_pattern(const RowPattern& pattern) const {
        const auto& columns = table_definition().columns;
        ResolvedPattern resolved;
        resolved.reserve(pattern.size());
        for (const auto& item : pattern) {
            const auto column = std::find_if(columns.begin(), columns.end(), [&](const auto& candidate) {
                return column_names_equal(candidate.name, item.first);
            });
            if (column == columns.end()) {
                throw std::invalid_argument("Table has no column named '" + item.first + "'");
            }
            const auto column_number = column->column_number;
            if (std::any_of(resolved.begin(), resolved.end(), [&](const auto& previous) {
                    return previous.first == column_number;
                })) {
                throw std::invalid_argument("Row pattern contains duplicate column names");
            }
            resolved.emplace_back(column_number, &item.second);
        }
        return resolved;
    }

    bool matches_pattern(const detail::EncodedTableRow& candidate,
                         const ResolvedPattern& pattern) const {
        const auto& columns = table_definition().columns;
        for (const auto& item : pattern) {
            const auto& column = columns.at(item.first);
            const Value actual = decode_column(candidate, column);
            const bool matched = column_matcher
                                     ? column_matcher(table_name(), column.name, *item.second, actual)
                                     : default_values_match(public_data_type(column.type),
                                                            *item.second, actual, unique_index);
            if (!matched) {
                return false;
            }
        }
        return true;
    }

    bool accepts(const detail::EncodedTableRow& candidate) const {
        if (!matches_prefix(candidate)) {
            return false;
        }
        if (!filter) {
            return true;
        }
        const Row row = RowCursor::make_row({candidate.page_number, candidate.row_number},
                                            decode(candidate));
        return filter(row);
    }

    // Pulls the next candidate from the streaming reader. The prefix check is applied here so a
    // bounded index cursor does not stop at a key that only shares the prefix bytes.
    std::optional<detail::EncodedTableRow> advance() {
        if (!index_reader) {
            return reader.next();
        }
        while (const auto location = index_reader->next()) {
            auto candidate = reader.read_at(location->page_number, location->row_number);
            if (matches_prefix(candidate)) {
                return candidate;
            }
        }
        return std::nullopt;
    }

    // Collects the rows the cursor would visit, in scan order, so navigation can move backwards
    // and jump to a RowId. The stream already consumed by next() is scanned again; a cursor is a
    // snapshot of the file, so the two passes agree.
    void materialize() {
        if (materialized) {
            return;
        }
        materialized = true;
        detail::TableRowReader scan(table->database->file, table_name(), table_definition());
        if (index_root) {
            auto index_scan = make_index_cursor();
            while (const auto location = index_scan->next()) {
                auto candidate = scan.read_at(location->page_number, location->row_number);
                if (accepts(candidate)) {
                    sequence.push_back({candidate.page_number, candidate.row_number});
                }
            }
        } else {
            while (const auto candidate = scan.next()) {
                if (accepts(*candidate)) {
                    sequence.push_back({candidate->page_number, candidate->row_number});
                }
            }
        }
        if (last_row) {
            const auto found = std::find(sequence.begin(), sequence.end(), *last_row);
            cursor_position = found == sequence.end()
                                  ? std::nullopt
                                  : std::optional<std::size_t>(
                                        static_cast<std::size_t>(found - sequence.begin()));
        }
    }

    std::optional<std::pair<RowId, std::vector<Value>>> read_position(std::size_t position) {
        const RowId id = sequence.at(position);
        detail::TableRowReader current(table->database->file, table_name(), table_definition());
        const auto candidate = current.read_at(id.page_number, id.row_number);
        return std::make_pair(id, decode(candidate));
    }

    bool current_matches(const RowPattern& pattern) {
        if (!last_row || at_end) {
            return false;
        }
        const auto resolved = resolve_pattern(pattern);
        detail::TableRowReader current(table->database->file, table_name(), table_definition());
        const auto candidate = current.read_at(last_row->page_number, last_row->row_number);
        return matches_pattern(candidate, resolved);
    }

    std::optional<std::pair<RowId, std::vector<Value>>> find_pattern(const RowPattern& pattern,
                                                                     bool from_beginning) {
        const auto resolved = resolve_pattern(pattern);
        const bool was_materialized = materialized;
        const auto saved_position = cursor_position;
        const bool saved_at_end = at_end;
        const auto saved_last_row = last_row;
        const auto restore = [&] {
            if (was_materialized) {
                cursor_position = saved_position;
            } else if (saved_last_row) {
                const auto found = std::find(sequence.begin(), sequence.end(), *saved_last_row);
                cursor_position = found == sequence.end()
                                      ? std::nullopt
                                      : std::optional<std::size_t>(
                                            static_cast<std::size_t>(found - sequence.begin()));
            } else {
                cursor_position.reset();
            }
            at_end = saved_at_end;
            last_row = saved_last_row;
        };

        try {
            materialize();
            const std::size_t start = from_beginning
                                          ? 0
                                          : (at_end ? sequence.size()
                                                    : (cursor_position ? *cursor_position + 1 : 0));
            detail::TableRowReader scan(table->database->file, table_name(), table_definition());
            for (std::size_t position = start; position < sequence.size(); ++position) {
                const RowId id = sequence[position];
                const auto candidate = scan.read_at(id.page_number, id.row_number);
                if (!matches_pattern(candidate, resolved)) {
                    continue;
                }
                cursor_position = position;
                at_end = false;
                last_row = id;
                return read_position(position);
            }
        } catch (...) {
            restore();
            throw;
        }
        restore();
        return std::nullopt;
    }

    std::shared_ptr<detail::TableState> table;
    std::optional<std::uint32_t> index_root;
    bool unique_index = false;
    std::optional<std::vector<std::uint8_t>> start_key;
    std::optional<std::vector<std::uint8_t>> stop_key;
    bool reverse = false;
    std::vector<std::uint16_t> projection;
    RowFilter filter;
    ErrorHandler inherited_error_handler;
    ErrorHandler error_handler;
    ColumnMatcher column_matcher;
    detail::TableRowReader reader;
    std::unique_ptr<detail::IndexEntryCursor> index_reader;
    std::vector<IndexPrefixPart> prefix;

    // Navigation state, filled once a backwards jump is requested.
    std::vector<RowId> sequence;
    bool materialized = false;
    std::optional<std::size_t> cursor_position;
    bool at_end = false;
    std::optional<RowId> last_row;
};

Row RowCursor::make_row(RowId id, std::vector<Value> values) {
    return Row(id, std::move(values));
}

RowCursor::RowCursor(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

RowCursor::~RowCursor() = default;

RowCursor::RowCursor(RowCursor&& other) noexcept = default;

RowCursor& RowCursor::operator=(RowCursor&& other) noexcept = default;

std::optional<Row> RowCursor::next() {
    if (!impl_) {
        return std::nullopt;
    }
    if (impl_->at_end) {
        return std::nullopt;
    }
    if (impl_->materialized) {
        const std::size_t position = impl_->cursor_position ? *impl_->cursor_position + 1 : 0;
        if (position >= impl_->sequence.size()) {
            impl_->at_end = true;
            return std::nullopt;
        }
        impl_->cursor_position = position;
        auto entry = impl_->read_position(position);
        impl_->last_row = entry->first;
        return make_row(entry->first, std::move(entry->second));
    }
    while (auto candidate = impl_->advance()) {
        if (!impl_->accepts(*candidate)) {
            continue;
        }
        auto values = impl_->decode(*candidate);
        const RowId id{candidate->page_number, candidate->row_number};
        impl_->last_row = id;
        return make_row(id, std::move(values));
    }
    return std::nullopt;
}

std::optional<Row> RowCursor::previous() {
    if (!impl_) {
        return std::nullopt;
    }
    impl_->materialize();
    if (impl_->sequence.empty()) {
        return std::nullopt;
    }
    std::optional<std::size_t> position;
    if (impl_->at_end) {
        position = impl_->sequence.size() - 1;
    } else if (impl_->cursor_position && *impl_->cursor_position > 0) {
        position = *impl_->cursor_position - 1;
    } else {
        return std::nullopt;
    }
    impl_->at_end = false;
    impl_->cursor_position = position;
    auto entry = impl_->read_position(*position);
    impl_->last_row = entry->first;
    return make_row(entry->first, std::move(entry->second));
}

std::optional<Row> RowCursor::first() {
    if (!impl_) {
        return std::nullopt;
    }
    impl_->materialize();
    if (impl_->sequence.empty()) {
        return std::nullopt;
    }
    impl_->at_end = false;
    impl_->cursor_position = 0;
    auto entry = impl_->read_position(0);
    impl_->last_row = entry->first;
    return make_row(entry->first, std::move(entry->second));
}

std::optional<Row> RowCursor::last() {
    if (!impl_) {
        return std::nullopt;
    }
    impl_->materialize();
    if (impl_->sequence.empty()) {
        return std::nullopt;
    }
    const std::size_t position = impl_->sequence.size() - 1;
    impl_->at_end = false;
    impl_->cursor_position = position;
    auto entry = impl_->read_position(position);
    impl_->last_row = entry->first;
    return make_row(entry->first, std::move(entry->second));
}

std::optional<Row> RowCursor::move_to(RowId row_id) {
    if (!impl_) {
        return std::nullopt;
    }
    impl_->materialize();
    const auto found = std::find(impl_->sequence.begin(), impl_->sequence.end(), row_id);
    if (found == impl_->sequence.end()) {
        return std::nullopt;
    }
    const auto position = static_cast<std::size_t>(found - impl_->sequence.begin());
    impl_->at_end = false;
    impl_->cursor_position = position;
    auto entry = impl_->read_position(position);
    impl_->last_row = entry->first;
    return make_row(entry->first, std::move(entry->second));
}

std::optional<RowId> RowCursor::position() const {
    if (!impl_) {
        return std::nullopt;
    }
    return impl_->last_row;
}

std::optional<Row> RowCursor::current() {
    if (!impl_ || impl_->at_end || !impl_->cursor_position) {
        return std::nullopt;
    }
    if (!impl_->materialized) {
        // Without a materialized sequence the current row is still the last one returned.
        if (!impl_->last_row) {
            return std::nullopt;
        }
        detail::TableRowReader current(impl_->table->database->file, impl_->table_name(),
                                       impl_->table_definition());
        const auto candidate = current.read_at(impl_->last_row->page_number,
                                               impl_->last_row->row_number);
        return make_row(*impl_->last_row, impl_->decode(candidate));
    }
    auto entry = impl_->read_position(*impl_->cursor_position);
    return make_row(entry->first, std::move(entry->second));
}

bool RowCursor::current_row_matches(const RowPattern& pattern) {
    return impl_ && impl_->current_matches(pattern);
}

std::optional<Row> RowCursor::find_first_row(const RowPattern& pattern) {
    if (!impl_) {
        return std::nullopt;
    }
    auto match = impl_->find_pattern(pattern, true);
    if (!match) {
        return std::nullopt;
    }
    return make_row(match->first, std::move(match->second));
}

std::optional<Row> RowCursor::find_next_row(const RowPattern& pattern) {
    if (!impl_) {
        return std::nullopt;
    }
    auto match = impl_->find_pattern(pattern, false);
    if (!match) {
        return std::nullopt;
    }
    return make_row(match->first, std::move(match->second));
}

void RowCursor::set_error_handler(ErrorHandler handler) {
    if (!impl_) {
        return;
    }
    impl_->error_handler = handler ? std::move(handler) : impl_->inherited_error_handler;
}

void RowCursor::set_column_matcher(ColumnMatcher matcher) {
    if (impl_) {
        impl_->column_matcher = std::move(matcher);
    }
}

namespace {

const IndexInfo& require_index(const detail::TableState& state, const std::string& index_name) {
    const auto& indexes = state.database->indexes.at(state.schema_index);
    const auto index = std::find_if(indexes.begin(), indexes.end(), [&](const IndexInfo& candidate) {
        return candidate.name == index_name;
    });
    if (index == indexes.end()) {
        throw std::invalid_argument("Table has no index named '" + index_name + "'");
    }
    return *index;
}

std::vector<IndexPrefixPart> encode_index_parts(const detail::TableState& state,
                                                const IndexInfo& index,
                                                const std::vector<Value>& values,
                                                bool allow_prefix = false) {
    if (values.empty() || values.size() > index.columns.size() ||
        (!allow_prefix && values.size() != index.columns.size())) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Index key has the wrong number of column values",
                            state.database->file.path());
    }
    std::vector<IndexPrefixPart> parts;
    parts.reserve(values.size());
    try {
        for (std::size_t number = 0; number < values.size(); ++number) {
            const auto& indexed = index.columns[number];
            const auto& column = resolve_index_column(state, indexed);
            parts.push_back({&column, !indexed.ascending,
                             detail::encode_jet4_index_key(column, values[number], !indexed.ascending)});
        }
    } catch (const std::invalid_argument& error) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation, error.what(),
                            state.database->file.path());
    }
    return parts;
}

std::vector<std::uint8_t> concatenate_index_parts(const std::vector<IndexPrefixPart>& parts) {
    std::vector<std::uint8_t> key;
    for (const auto& part : parts) {
        key.insert(key.end(), part.key.begin(), part.key.end());
    }
    return key;
}

std::vector<std::uint8_t> encode_index_bound(const detail::TableState& state, const IndexInfo& index,
                                             const std::vector<Value>& values) {
    return detail::truncate_jet4_index_key(concatenate_index_parts(encode_index_parts(state, index, values)));
}

std::optional<std::vector<std::uint8_t>> after_index_prefix(std::vector<std::uint8_t> key) {
    while (!key.empty() && key.back() == 0xff) {
        key.pop_back();
    }
    if (key.empty()) {
        return std::nullopt;
    }
    ++key.back();
    return key;
}

}

namespace {

// Maps column names to their position in the table definition; the comparison ignores ASCII case
// like the rest of the catalog lookups.
std::vector<std::uint16_t> resolve_projection(const detail::TableState& state,
                                              const std::vector<std::string>& column_names) {
    const auto& definition = state.database->schema.tables.at(state.schema_index).definition;
    std::vector<std::uint16_t> projection;
    projection.reserve(column_names.size());
    for (const auto& name : column_names) {
        const auto found = std::find_if(definition.columns.begin(), definition.columns.end(),
                                        [&](const auto& column) {
            return column.name.size() == name.size() &&
                   std::equal(column.name.begin(), column.name.end(), name.begin(),
                              [](char left, char right) {
                                  return (left >= 'A' && left <= 'Z' ? left + 32 : left) ==
                                         (right >= 'A' && right <= 'Z' ? right + 32 : right);
                              });
        });
        if (found == definition.columns.end()) {
            throw std::invalid_argument("Table has no column named '" + name + "'");
        }
        projection.push_back(static_cast<std::uint16_t>(found - definition.columns.begin()));
    }
    if (projection.empty()) {
        throw std::invalid_argument("A column projection needs at least one column name");
    }
    return projection;
}

}  // namespace

RowCursor Table::rows() const {
    checked_state(state_);
    return RowCursor(std::make_unique<RowCursor::Impl>(state_));
}

RowCursor Table::rows(const std::vector<std::string>& column_names, RowFilter filter) const {
    const auto& state = checked_state(state_);
    return RowCursor(std::make_unique<RowCursor::Impl>(state_, std::nullopt, false,
                                                       std::nullopt, std::nullopt, false,
                                                       resolve_projection(state, column_names),
                                                       std::move(filter)));
}

RowCursor Table::rows_by_index(const std::string& index_name) const {
    const auto& state = checked_state(state_);
    const auto& indexes = state.database->indexes.at(state.schema_index);
    const auto index = std::find_if(indexes.begin(), indexes.end(), [&](const IndexInfo& candidate) {
        return candidate.name == index_name;
    });
    if (index == indexes.end()) {
        throw std::invalid_argument("Table has no index named '" + index_name + "'");
    }
    return RowCursor(std::make_unique<RowCursor::Impl>(state_, index->root_page_number,
                                                       index->unique));
}

RowCursor Table::rows_by_index(const std::string& index_name,
                               const std::vector<std::string>& column_names,
                               RowFilter filter) const {
    const auto& state = checked_state(state_);
    const auto& index = require_index(state, index_name);
    return RowCursor(std::make_unique<RowCursor::Impl>(state_, index.root_page_number,
                                                       index.unique, std::nullopt, std::nullopt, false,
                                                       resolve_projection(state, column_names),
                                                       std::move(filter)));
}

RowCursor Table::rows_by_index_from(const std::string& index_name, const Value& start) const {
    return rows_by_index_from(index_name, std::vector<Value>{start});
}

RowCursor Table::rows_by_index_from(const std::string& index_name, const std::vector<Value>& start) const {
    const auto& state = checked_state(state_);
    const auto& index = require_index(state, index_name);
    auto start_key = encode_index_bound(state, index, start);
    return RowCursor(std::make_unique<RowCursor::Impl>(state_,
                                                       index.root_page_number,
                                                       index.unique,
                                                       std::move(start_key),
                                                       std::nullopt));
}

RowCursor Table::rows_by_index_range(const std::string& index_name,
                                     const Value& start,
                                     const Value& stop) const {
    return rows_by_index_range(index_name, std::vector<Value>{start}, std::vector<Value>{stop});
}

RowCursor Table::rows_by_index_range(const std::string& index_name,
                                     const std::vector<Value>& start,
                                     const std::vector<Value>& stop) const {
    const auto& state = checked_state(state_);
    const auto& index = require_index(state, index_name);
    auto start_key = encode_index_bound(state, index, start);
    auto stop_key = encode_index_bound(state, index, stop);
    return RowCursor(std::make_unique<RowCursor::Impl>(state_,
                                                       index.root_page_number,
                                                       index.unique,
                                                       std::move(start_key),
                                                       std::move(stop_key)));
}

RowCursor Table::rows_by_index_reverse(const std::string& index_name) const {
    const auto& state = checked_state(state_);
    const auto& indexes = state.database->indexes.at(state.schema_index);
    const auto index = std::find_if(indexes.begin(), indexes.end(), [&](const IndexInfo& candidate) {
        return candidate.name == index_name;
    });
    if (index == indexes.end()) {
        throw std::invalid_argument("Table has no index named '" + index_name + "'");
    }
    return RowCursor(
        std::make_unique<RowCursor::Impl>(state_, index->root_page_number, index->unique,
                                          std::nullopt, std::nullopt, true));
}

RowCursor Table::rows_by_index_range_reverse(const std::string& index_name,
                                             const Value& start,
                                             const Value& stop) const {
    return rows_by_index_range_reverse(index_name, std::vector<Value>{start}, std::vector<Value>{stop});
}

RowCursor Table::rows_by_index_range_reverse(const std::string& index_name,
                                             const std::vector<Value>& start,
                                             const std::vector<Value>& stop) const {
    const auto& state = checked_state(state_);
    const auto& index = require_index(state, index_name);
    auto start_key = encode_index_bound(state, index, start);
    auto stop_key = encode_index_bound(state, index, stop);
    return RowCursor(std::make_unique<RowCursor::Impl>(state_,
                                                       index.root_page_number,
                                                       index.unique,
                                                       std::move(start_key),
                                                       std::move(stop_key),
                                                       true));
}

RowCursor Table::rows_by_index_prefix(const std::string& index_name, const std::vector<Value>& prefix,
                                      bool reverse) const {
    const auto& state = checked_state(state_);
    const auto& index = require_index(state, index_name);
    auto parts = encode_index_parts(state, index, prefix, true);
    auto start = concatenate_index_parts(parts);
    if (parts.size() == index.columns.size()) {
        start = detail::truncate_jet4_index_key(std::move(start));
    } else if (start.size() > detail::jet4_max_index_key_length - 2) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "An index prefix longer than 508 encoded bytes cannot be scanned safely",
                            state.database->file.path());
    }
    auto stop = after_index_prefix(start);
    auto cursor = std::make_unique<RowCursor::Impl>(state_, index.root_page_number,
                                                   index.unique, std::move(start),
                                                   std::move(stop), reverse);
    cursor->prefix = std::move(parts);
    return RowCursor(std::move(cursor));
}

std::optional<Row> Table::find_row_by_index(const std::string& index_name,
                                            const Value& key) const {
    return find_row_by_index(index_name, std::vector<Value>{key});
}

std::optional<Row> Table::find_row_by_index(const std::string& index_name,
                                            const std::vector<Value>& key) const {
    const auto& state = checked_state(state_);
    const auto& table = state.database->schema.tables[state.schema_index];
    const auto& index = require_index(state, index_name);
    const auto encoded_key = encode_index_bound(state, index, key);

    detail::IndexEntryCursor cursor(state.database->file,
                                    table.name,
                                    table.definition_page_number,
                                    index.root_page_number,
                                    encoded_key,
                                    std::nullopt);
    const auto entry = cursor.next_entry();
    if (!entry || entry->key != encoded_key) {
        return std::nullopt;
    }

    detail::TableRowReader reader(state.database->file, table.name, table.definition);
    const auto encoded_row = reader.read_at(entry->row.page_number, entry->row.row_number);
    RowCursor::Impl decoder(state_);
    return Row({entry->row.page_number, entry->row.row_number}, decoder.decode(encoded_row));
}

}  // namespace rea_jackcess

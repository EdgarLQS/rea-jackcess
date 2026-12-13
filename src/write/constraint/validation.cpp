#include "catalog/row_reader.hpp"
#include "catalog/table_definition.hpp"
#include "expression/expression.hpp"
#include "index/index_cursor.hpp"
#include "page/page_types.hpp"
#include "page/page_writer.hpp"
#include "util/little_endian.hpp"
#include "value/jet4_value.hpp"
#include "write/constraint/validation.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/row/errors.hpp"
#include "write/row/row_encoder.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace rea_jackcess::detail {

static std::string_view trim_expression(std::string_view text) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = text.find_first_not_of(whitespace);
    return first == std::string_view::npos
        ? std::string_view{} : text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

static std::optional<double> parse_floating_validation_token(std::string_view& text) {
    text = trim_expression(text);
    if (!text.empty() && text.front() == '+') {
        text.remove_prefix(1);
        if (text.empty() || text.front() == '+' || text.front() == '-') {
            return std::nullopt;
        }
    }
    if (text.empty()) {
        return std::nullopt;
    }
    double value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(),
                                        value, std::chars_format::general);
    if (parsed.ec != std::errc{} || parsed.ptr == text.data() || !std::isfinite(value)) {
        return std::nullopt;
    }
    text.remove_prefix(static_cast<std::size_t>(parsed.ptr - text.data()));
    return value;
}

struct DecimalValidationNumber {
    bool negative;
    std::string digits;
    std::int64_t scale;
};

static std::optional<DecimalValidationNumber> parse_decimal_validation_token(std::string_view& text) {
    text = trim_expression(text);
    if (text.empty()) {
        return std::nullopt;
    }

    std::size_t position = 0;
    bool negative = false;
    if (text[position] == '+' || text[position] == '-') {
        negative = text[position] == '-';
        if (++position == text.size()) {
            return std::nullopt;
        }
    }

    std::string digits;
    digits.reserve(text.size());
    std::size_t fraction_digits = 0;
    bool decimal_point_seen = false;
    bool digit_seen = false;
    for (; position < text.size() && text[position] != 'e' && text[position] != 'E'; ++position) {
        const char character = text[position];
        if (character == '.') {
            if (decimal_point_seen) {
                return std::nullopt;
            }
            decimal_point_seen = true;
            continue;
        }
        if (character < '0' || character > '9') {
            break;
        }
        digits.push_back(character);
        digit_seen = true;
        if (decimal_point_seen) {
            ++fraction_digits;
        }
    }
    if (!digit_seen) {
        return std::nullopt;
    }

    std::int64_t exponent = 0;
    if (position < text.size() && (text[position] == 'e' || text[position] == 'E')) {
        ++position;
        bool negative_exponent = false;
        if (position < text.size() && (text[position] == '+' || text[position] == '-')) {
            negative_exponent = text[position] == '-';
            ++position;
        }
        const auto exponent_start = position;
        constexpr std::int64_t maximum_exponent = std::numeric_limits<std::int32_t>::max();
        for (; position < text.size() && text[position] >= '0' && text[position] <= '9'; ++position) {
            const auto digit = static_cast<std::int64_t>(text[position] - '0');
            if (exponent > (maximum_exponent - digit) / 10) {
                return std::nullopt;
            }
            exponent = exponent * 10 + digit;
        }
        if (position == exponent_start) {
            return std::nullopt;
        }
        if (negative_exponent) {
            exponent = -exponent;
        }
    }

    if (fraction_digits > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
        return std::nullopt;
    }
    const std::int64_t scale = static_cast<std::int64_t>(fraction_digits) - exponent;
    if (scale < std::numeric_limits<std::int32_t>::min() ||
        scale > std::numeric_limits<std::int32_t>::max()) {
        return std::nullopt;
    }

    const auto first_significant = digits.find_first_not_of('0');
    if (first_significant == std::string::npos) {
        text.remove_prefix(position);
        digits = "0";
        negative = false;
        return DecimalValidationNumber{negative, std::move(digits), 0};
    }
    digits.erase(0, first_significant);
    text.remove_prefix(position);
    return DecimalValidationNumber{negative, std::move(digits), scale};
}

static int compare_decimal_validation_numbers(const DecimalValidationNumber& left,
                                       const DecimalValidationNumber& right) {
    const bool left_zero = left.digits == "0";
    const bool right_zero = right.digits == "0";
    if (left_zero || right_zero) {
        if (left_zero && right_zero) return 0;
        if (left_zero) return right.negative ? 1 : -1;
        return left.negative ? -1 : 1;
    }
    if (left.negative != right.negative) {
        return left.negative ? -1 : 1;
    }

    const std::int64_t left_order = static_cast<std::int64_t>(left.digits.size()) - left.scale;
    const std::int64_t right_order = static_cast<std::int64_t>(right.digits.size()) - right.scale;
    int magnitude_order = 0;
    if (left_order != right_order) {
        magnitude_order = left_order < right_order ? -1 : 1;
    } else {
        const auto digit_count = std::max(left.digits.size(), right.digits.size());
        for (std::size_t index = 0; index < digit_count; ++index) {
            const char left_digit = index < left.digits.size() ? left.digits[index] : '0';
            const char right_digit = index < right.digits.size() ? right.digits[index] : '0';
            if (left_digit != right_digit) {
                magnitude_order = left_digit < right_digit ? -1 : 1;
                break;
            }
        }
    }
    return left.negative ? -magnitude_order : magnitude_order;
}

static std::optional<DecimalValidationNumber> decimal_value_for_validation(const Value& value) {
    const auto* decimal = std::get_if<DecimalValue>(&value);
    if (decimal == nullptr) {
        return std::nullopt;
    }
    std::string_view text(decimal->text);
    auto parsed = parse_decimal_validation_token(text);
    if (!parsed || !trim_expression(text).empty()) {
        return std::nullopt;
    }
    return parsed;
}

static std::optional<std::string> date_only_default_to_iso8601(std::string_view expression) {
    if (expression.size() < 8 || expression.front() != '#' || expression.back() != '#') {
        return std::nullopt;
    }
    const auto literal = expression.substr(1, expression.size() - 2);
    const auto first_separator = literal.find('/');
    const auto second_separator = first_separator == std::string_view::npos
                                      ? std::string_view::npos
                                      : literal.find('/', first_separator + 1);
    if (first_separator == std::string_view::npos || second_separator == std::string_view::npos ||
        literal.find('/', second_separator + 1) != std::string_view::npos) {
        return std::nullopt;
    }
    const auto month_text = literal.substr(0, first_separator);
    const auto day_text = literal.substr(first_separator + 1, second_separator - first_separator - 1);
    const auto year_text = literal.substr(second_separator + 1);
    const auto parse_component = [](std::string_view text, int& value) {
        if (text.empty()) return false;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
    };
    int month = 0;
    int day = 0;
    int year = 0;
    if (month_text.size() > 2 || day_text.size() > 2 || year_text.size() != 4 ||
        !parse_component(month_text, month) || !parse_component(day_text, day) ||
        !parse_component(year_text, year)) {
        return std::nullopt;
    }
    static constexpr int days_per_month[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year < 100 || month < 1 || month > 12) {
        return std::nullopt;
    }
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    const int last_day = month == 2 && leap ? 29 : days_per_month[month];
    if (day < 1 || day > last_day) {
        return std::nullopt;
    }
    const auto padded_month = month < 10 ? "0" + std::to_string(month) : std::to_string(month);
    const auto padded_day = day < 10 ? "0" + std::to_string(day) : std::to_string(day);
    return std::string(year_text) + "-" + padded_month + "-" + padded_day + "T00:00";
}

// Current local time as the ISO-8601 text Now()/Date() produce ("YYYY-MM-DDTHH:MM").
static std::string current_iso8601() {
    const auto now = std::chrono::system_clock::now();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    const std::time_t local = static_cast<std::time_t>(seconds);
    std::tm broken{};
    localtime_r(&local, &broken);
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M", &broken);
    return std::string(buffer);
}

// Converts an evaluated expression value to the storage type of a default-valued column.
static bool expression_truthy(const Value& v) {
    if (auto* b = std::get_if<bool>(&v)) return *b;
    if (std::holds_alternative<std::monostate>(v)) return false;
    return true;
}
static double expression_number(const Value& v) {
    if (auto* i = std::get_if<std::int8_t>(&v)) return *i;
    if (auto* i = std::get_if<std::int16_t>(&v)) return *i;
    if (auto* i = std::get_if<std::int32_t>(&v)) return *i;
    if (auto* i = std::get_if<std::int64_t>(&v)) return static_cast<double>(*i);
    if (auto* f = std::get_if<float>(&v)) return *f;
    if (auto* d = std::get_if<double>(&v)) return *d;
    if (auto* d = std::get_if<DecimalValue>(&v)) return std::stod(d->text);
    if (auto* s = std::get_if<std::string>(&v)) return std::stod(*s);
    throw std::invalid_argument("Expression: default value is not numeric");
}
static std::string expression_number_text(const Value& v) {
    if (auto* d = std::get_if<DecimalValue>(&v)) return d->text;
    const double number = expression_number(v);
    if (number == std::floor(number) && std::abs(number) < 1e15) {
        return std::to_string(static_cast<std::int64_t>(number)) + ".0000";
    }
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.4f", number);
    return std::string(buffer);
}
static Value expression_to_text_column(const PageFile& file, const ReadableTableSchema& table,
                                const ColumnDefinition& column, const Value& v) {
    std::string text;
    if (auto* s = std::get_if<std::string>(&v)) text = *s;
    else if (auto* m = std::get_if<MemoValue>(&v)) text = m->text;
    else if (auto* b = std::get_if<bool>(&v)) text = *b ? "True" : "False";
    else if (std::holds_alternative<std::monostate>(v)) return {};
    else if (auto* d = std::get_if<DecimalValue>(&v)) text = d->text;
    else if (std::holds_alternative<std::int8_t>(v) || std::holds_alternative<std::int16_t>(v) ||
             std::holds_alternative<std::int32_t>(v) || std::holds_alternative<std::int64_t>(v) ||
             std::holds_alternative<float>(v) || std::holds_alternative<double>(v)) {
        const double number = expression_number(v);
        text = (number == std::floor(number) && std::abs(number) < 1e15)
                   ? std::to_string(static_cast<std::int64_t>(number))
                   : std::to_string(number);
    } else {
        unsupported_column_write(file, table, column, "Expression: default value is not text-compatible");
    }
    if (column.type == 0x0c) return MemoValue{std::move(text), {}};
    return text;
}

// Encodes a scalar result value as the raw stored bytes for a Jet type code (little-endian). This
// covers the fixed numeric/boolean/GUID results a calculated column commonly produces.
static std::vector<std::uint8_t> encode_scalar_storage(std::uint8_t type_code, const Value& value) {
    std::vector<std::uint8_t> out;
    const auto put = [&](std::uint64_t v, std::size_t n) {
        out.resize(n);
        for (std::size_t i = 0; i < n; ++i) out[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xff);
    };
    if (type_code == 0x01) {  // stored in the null mask by the reader; emit nothing
        return {};
    }
    switch (type_code) {
        case 0x02: if (auto* v = std::get_if<std::int8_t>(&value)) { put(static_cast<std::uint8_t>(*v), 1); return out; } break;
        case 0x03: if (auto* v = std::get_if<std::int16_t>(&value)) { put(static_cast<std::uint16_t>(*v), 2); return out; } break;
        case 0x04: if (auto* v = std::get_if<std::int32_t>(&value)) { put(static_cast<std::uint32_t>(*v), 4); return out; } break;
        case 0x06: if (auto* v = std::get_if<float>(&value)) { std::uint32_t b; std::memcpy(&b, v, 4); put(b, 4); return out; } break;
        case 0x07: if (auto* v = std::get_if<double>(&value)) { std::uint64_t b; std::memcpy(&b, v, 8); put(b, 8); return out; } break;
        default: break;
    }
    throw std::invalid_argument("Calculated column result type is not supported for storage");
}

// Evaluates a calculated column's expression against the row and encodes the stored cell, matching
// the layout the reader decodes with unwrap_calculated_value: 16 zero bytes, the payload length
// (u32) at offset 16, 4 zero bytes, then the result payload for the calculated result type.
std::vector<std::uint8_t> encode_calculated_cell(const PageFile& file,
                                                 const ReadableTableSchema& table,
                                                 const ColumnDefinition& column,
                                                 const std::vector<Value>& row) {
    const auto same_name = [](std::string_view a, std::string_view b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
            return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
        });
    };
    const auto resolve = [&](std::string_view name) -> Value {
        for (std::size_t c = 0; c < table.definition.columns.size() && c < row.size(); ++c) {
            if (same_name(table.definition.columns[c].name, name)) {
                return row[c];
            }
        }
        return std::monostate{};
    };
    const Value result = evaluate_expression(*column.calculated_expression, resolve, current_iso8601());
    const std::uint8_t result_type = column.calculated_result_type.value_or(column.type);
    std::vector<std::uint8_t> payload;
    if (auto* text = std::get_if<std::string>(&result)) {
        payload = encode_utf8_text(file, table, column, *text, text->size(), "Calculated text value");
    } else if (auto* memo = std::get_if<MemoValue>(&result)) {
        payload = encode_memo_text(file, table, column, memo->text);
    } else if (auto* date = std::get_if<DateTimeValue>(&result)) {
        if (result_type == 0x14) {
            payload = encode_extended_date_time(date->iso8601);
        } else {
            const double serial = encode_date_serial(file, table, column, date->iso8601);
            payload.resize(8);
            std::memcpy(payload.data(), &serial, 8);
        }
    } else if (std::holds_alternative<std::monostate>(result)) {
        payload.clear();
    } else {
        payload = encode_scalar_storage(result_type, result);
    }
    std::vector<std::uint8_t> cell(20, 0);
    write_u32(cell, 16, static_cast<std::uint32_t>(payload.size()));
    cell.insert(cell.end(), payload.begin(), payload.end());
    return cell;
}

Value evaluate_column_default(const PageFile& file, const ReadableTableSchema& table,
                              const ColumnDefinition& column) {
    auto expression = trim_expression(*column.default_expression);
    if (!expression.empty() && expression.front() == '=') {
        expression = trim_expression(expression.substr(1));
    }
    if (expression.empty()) {
        return {};
    }
    std::string keyword(expression);
    for (auto& c : keyword) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    if (keyword == "null") {
        return {};
    }
    if (column.type == 0x01) {
        if (keyword == "true" || keyword == "yes" || keyword == "-1") return true;
        if (keyword == "false" || keyword == "no" || keyword == "0") return false;
    }
    if ((column.type == 0x0a || column.type == 0x0c) && expression.size() >= 2 &&
        (expression.front() == '"' || expression.front() == char{39}) &&
        expression.back() == expression.front() && expression.find('&') == std::string_view::npos) {
        std::string text;
        for (std::size_t i = 1; i + 1 < expression.size(); ++i) {
            if (expression[i] == expression.front()) {
                ++i;
                if (i + 1 >= expression.size() || expression[i] != expression.front()) {
                    unsupported_column_write(file, table, column, "Unsupported default expression");
                }
            }
            text.push_back(expression[i]);
        }
        if (column.type == 0x0c) {
            return MemoValue{std::move(text), {}};
        }
        return text;
    }

    const auto numeric_literal = expression.front() == '+' ? expression.substr(1) : expression;
    if (column.type == 0x06) {
        float number{};
        if (!numeric_literal.empty()) {
            const auto parsed = std::from_chars(numeric_literal.data(),
                                                numeric_literal.data() + numeric_literal.size(),
                                                number,
                                                std::chars_format::general);
            if (parsed.ec == std::errc{} && parsed.ptr == numeric_literal.data() + numeric_literal.size() &&
                std::isfinite(number)) {
                return number;
            }
        }
        unsupported_column_write(file, table, column, "Unsupported floating-point default expression");
    }
    if (column.type == 0x07) {
        double number{};
        if (!numeric_literal.empty()) {
            const auto parsed = std::from_chars(numeric_literal.data(),
                                                numeric_literal.data() + numeric_literal.size(),
                                                number,
                                                std::chars_format::general);
            if (parsed.ec == std::errc{} && parsed.ptr == numeric_literal.data() + numeric_literal.size() &&
                std::isfinite(number)) {
                return number;
            }
        }
        unsupported_column_write(file, table, column, "Unsupported floating-point default expression");
    }
    if (column.type == 0x05) {
        try {
            (void)jet4_money_scaled_value(numeric_literal);
            return DecimalValue{std::string(numeric_literal)};
        } catch (const std::invalid_argument&) {
            unsupported_column_write(file, table, column, "Unsupported MONEY default expression");
        }
    }
    if (column.type == 0x08) {
        if (const auto date = date_only_default_to_iso8601(expression)) {
            return DateTimeValue{*date};
        }
        unsupported_column_write(file, table, column,
                                 "Unsupported SHORT_DATE_TIME default expression");
    }

    const auto digits = numeric_literal;
    std::int32_t number{};
    if (!digits.empty()) {
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), number);
        if (parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size()) {
            if (column.type == 0x04) return number;
            if (column.type == 0x03 && number >= INT16_MIN && number <= INT16_MAX) {
                return static_cast<std::int16_t>(number);
            }
            if (column.type == 0x02 && number >= 0 && number <= UINT8_MAX) {
                return static_cast<std::int8_t>(static_cast<std::uint8_t>(number));
            }
        }
    }
    // Fall back to the general expression evaluator (operators, functions, concatenation) and
    // coerce the result to the column's storage type.
    Value evaluated;
    try {
        evaluated = evaluate_expression(*column.default_expression, {}, current_iso8601());
    } catch (const std::invalid_argument& error) {
        unsupported_column_write(file, table, column, error.what());
    }
    if (std::holds_alternative<std::monostate>(evaluated)) {
        return {};
    }
    switch (column.type) {
        case 0x0a:  // TEXT
        case 0x0c:  // MEMO
            return expression_to_text_column(file, table, column, evaluated);
        case 0x01:  // BOOLEAN
            return expression_truthy(evaluated);
        case 0x02: return static_cast<std::int8_t>(expression_number(evaluated));
        case 0x03: return static_cast<std::int16_t>(expression_number(evaluated));
        case 0x04: return static_cast<std::int32_t>(expression_number(evaluated));
        case 0x05: return DecimalValue{expression_number_text(evaluated)};
        case 0x06: return static_cast<float>(expression_number(evaluated));
        case 0x07: return expression_number(evaluated);
        default:
            break;
    }
    unsupported_column_write(file, table, column, "Unsupported default expression");
}

bool has_column_validators(const Jet4WriteContext& context, std::size_t table_index) {
    if (!context.column_validators || table_index >= context.column_validators->size()) {
        return false;
    }
    const auto& validators = context.column_validators->at(table_index);
    return std::any_of(validators.begin(), validators.end(), [](const auto& validator) {
        return static_cast<bool>(validator);
    });
}

void apply_column_validators(const Jet4WriteContext& context,
                             std::size_t table_index,
                             std::vector<Value>& values) {
    if (!has_column_validators(context, table_index)) {
        return;
    }
    if (!context.columns || table_index >= context.columns->size()) {
        throw std::logic_error("Column validator metadata is unavailable");
    }
    const auto& columns = context.columns->at(table_index);
    const auto& validators = context.column_validators->at(table_index);
    if (values.size() != columns.size() || validators.size() != columns.size()) {
        throw std::invalid_argument("Row value count does not match the table column count");
    }
    for (std::size_t i = 0; i < validators.size(); ++i) {
        if (validators[i]) {
            values[i] = validators[i](columns[i], values[i]);
        }
    }
}

static std::optional<std::int64_t> integer_value_for_validation(const Value& value) {
    if (const auto* byte = std::get_if<std::int8_t>(&value)) {
        return static_cast<std::uint8_t>(*byte);
    }
    if (const auto* small = std::get_if<std::int16_t>(&value)) {
        return *small;
    }
    if (const auto* integer = std::get_if<std::int32_t>(&value)) {
        return *integer;
    }
    return std::nullopt;
}

static std::optional<double> floating_value_for_validation(const Value& value) {
    if (const auto* single = std::get_if<float>(&value)) {
        return static_cast<double>(*single);
    }
    if (const auto* number = std::get_if<double>(&value)) {
        return *number;
    }
    return std::nullopt;
}

bool ascii_equal_ignore_case(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    return std::equal(left.begin(), left.end(), right.begin(), [](unsigned char a, unsigned char b) {
        const auto fold = [](unsigned char value) {
            return value >= 'A' && value <= 'Z'
                       ? static_cast<unsigned char>(value - 'A' + 'a')
                       : value;
        };
        return fold(a) == fold(b);
    });
}

class TableValidationParser {
public:
    TableValidationParser(const PageFile& file,
                          const ReadableTableSchema& table,
                          const TableDefinition& definition,
                          const std::vector<Value>& row,
                          std::string_view expression)
        : file_(file), table_(table), definition_(definition), row_(row), expression_(expression) {}

    bool evaluate() {
        const bool accepted = parse_or_expression();
        skip_whitespace();
        if (position_ != expression_.size()) {
            unsupported_table_write(file_, table_.name, "Unsupported table validation rule expression");
        }
        return accepted;
    }

private:
    void skip_whitespace() {
        while (position_ < expression_.size()) {
            const char value = expression_[position_];
            if (value != ' ' && value != '\t' && value != '\r' && value != '\n') {
                break;
            }
            ++position_;
        }
    }

    bool consume(char value) {
        skip_whitespace();
        if (position_ == expression_.size() || expression_[position_] != value) {
            return false;
        }
        ++position_;
        return true;
    }

    bool consume_keyword(std::string_view keyword) {
        skip_whitespace();
        if (expression_.size() - position_ < keyword.size()) {
            return false;
        }
        if (position_ > 0) {
            const auto previous = static_cast<unsigned char>(expression_[position_ - 1]);
            if ((previous >= 'A' && previous <= 'Z') || (previous >= 'a' && previous <= 'z') ||
                (previous >= '0' && previous <= '9') || previous == '_') {
                return false;
            }
        }
        for (std::size_t i = 0; i < keyword.size(); ++i) {
            const auto value = static_cast<unsigned char>(expression_[position_ + i]);
            const auto folded = value >= 'A' && value <= 'Z'
                                    ? static_cast<unsigned char>(value - 'A' + 'a')
                                    : value;
            if (folded != static_cast<unsigned char>(keyword[i])) {
                return false;
            }
        }
        const auto end = position_ + keyword.size();
        if (end < expression_.size()) {
            const auto next = static_cast<unsigned char>(expression_[end]);
            if ((next >= 'A' && next <= 'Z') || (next >= 'a' && next <= 'z') ||
                (next >= '0' && next <= '9') || next == '_') {
                return false;
            }
        }
        position_ = end;
        return true;
    }

    bool consume_and() {
        return consume_keyword("and");
    }

    bool consume_or() {
        return consume_keyword("or");
    }

    bool parse_and_expression() {
        bool accepted = parse_primary();
        while (consume_and()) {
            const bool right = parse_primary();
            accepted = accepted && right;
        }
        return accepted;
    }

    bool parse_or_expression() {
        bool accepted = parse_and_expression();
        while (consume_or()) {
            const bool right = parse_and_expression();
            accepted = accepted || right;
        }
        return accepted;
    }

    bool parse_primary() {
        skip_whitespace();
        if (consume('(')) {
            const bool accepted = parse_or_expression();
            if (!consume(')')) {
                unsupported_table_write(file_, table_.name,
                                        "Unclosed parenthesis in table validation rule");
            }
            return accepted;
        }
        return parse_comparison();
    }

    std::int64_t parse_integer_literal() {
        skip_whitespace();
        if (position_ == expression_.size()) {
            unsupported_table_write(file_, table_.name,
                                    "Expected an integer operand in table validation rule");
        }
        if (expression_[position_] == '+') {
            ++position_;
            if (position_ == expression_.size() || expression_[position_] == '+' ||
                expression_[position_] == '-') {
                unsupported_table_write(file_, table_.name,
                                        "Expected an integer operand in table validation rule");
            }
        }
        std::int64_t value{};
        const char* begin = expression_.data() + position_;
        const char* end = expression_.data() + expression_.size();
        const auto parsed = std::from_chars(begin, end, value);
        if (parsed.ec != std::errc{} || parsed.ptr == begin) {
            unsupported_table_write(file_, table_.name,
                                    "Expected an integer operand in table validation rule");
        }
        position_ = static_cast<std::size_t>(parsed.ptr - expression_.data());
        return value;
    }

    double parse_floating_point_literal() {
        skip_whitespace();
        auto remaining = expression_.substr(position_);
        const auto value = parse_floating_validation_token(remaining);
        if (!value) {
            unsupported_table_write(file_, table_.name,
                                    "Expected a finite numeric operand in table validation rule");
        }
        position_ = expression_.size() - remaining.size();
        return *value;
    }

    DecimalValidationNumber parse_decimal_literal() {
        skip_whitespace();
        auto remaining = expression_.substr(position_);
        auto value = parse_decimal_validation_token(remaining);
        if (!value) {
            unsupported_table_write(file_, table_.name,
                                    "Expected a finite decimal operand in table validation rule");
        }
        position_ = expression_.size() - remaining.size();
        return std::move(*value);
    }

    bool parse_comparison() {
        if (!consume('[')) {
            unsupported_table_write(file_, table_.name,
                                    "Table validation comparisons must reference named columns");
        }
        const auto name_start = position_;
        while (position_ < expression_.size() && expression_[position_] != ']') {
            ++position_;
        }
        if (position_ == expression_.size() || position_ == name_start) {
            unsupported_table_write(file_, table_.name,
                                    "Invalid column reference in table validation rule");
        }
        const auto name = expression_.substr(name_start, position_ - name_start);
        ++position_;
        const auto column = std::find_if(definition_.columns.begin(), definition_.columns.end(),
                                         [&](const auto& item) {
                                             return ascii_equal_ignore_case(item.name, name);
                                         });
        if (column == definition_.columns.end()) {
            unsupported_table_write(file_, table_.name,
                                    "Table validation references an unknown column");
        }
        const auto column_index = static_cast<std::size_t>(std::distance(definition_.columns.begin(), column));

        skip_whitespace();
        if (consume_keyword("is")) {
            const bool is_not = consume_keyword("not");
            if (!consume_keyword("null")) {
                unsupported_table_write(file_, table_.name,
                                        "Expected NULL after IS in table validation rule");
            }
            if (column_index >= row_.size()) {
                unsupported_table_write(file_, table_.name,
                                        "Table validation row is missing a referenced column");
            }
            const bool null_value = std::holds_alternative<std::monostate>(row_[column_index]);
            return null_value != is_not;
        }
        const bool integer_column = column->type >= 0x02 && column->type <= 0x04;
        const bool floating_column = column->type == 0x06 || column->type == 0x07;
        const bool money_column = column->type == 0x05;
        if (!integer_column && !floating_column && !money_column) {
            unsupported_table_write(file_, table_.name,
                                    "Table validation comparisons require supported numeric columns");
        }

        if (consume_keyword("between")) {
            if (integer_column) {
                auto lower = parse_integer_literal();
                if (!consume_keyword("and")) {
                    unsupported_table_write(file_, table_.name,
                                            "Expected AND between table validation bounds");
                }
                auto upper = parse_integer_literal();
                if (lower > upper) std::swap(lower, upper);
                const auto value = column_index < row_.size()
                                       ? integer_value_for_validation(row_[column_index])
                                       : std::nullopt;
                return value ? *value >= lower && *value <= upper : false;
            }
            if (floating_column) {
                auto lower = parse_floating_point_literal();
                if (!consume_keyword("and")) {
                    unsupported_table_write(file_, table_.name,
                                            "Expected AND between table validation bounds");
                }
                auto upper = parse_floating_point_literal();
                if (lower > upper) std::swap(lower, upper);
                const auto value = column_index < row_.size()
                                       ? floating_value_for_validation(row_[column_index])
                                       : std::nullopt;
                return value ? *value >= lower && *value <= upper : false;
            }
            auto lower = parse_decimal_literal();
            if (!consume_keyword("and")) {
                unsupported_table_write(file_, table_.name,
                                        "Expected AND between table validation bounds");
            }
            auto upper = parse_decimal_literal();
            if (compare_decimal_validation_numbers(lower, upper) > 0) std::swap(lower, upper);
            const auto value = column_index < row_.size()
                                   ? decimal_value_for_validation(row_[column_index])
                                   : std::nullopt;
            if (!value) return false;
            return compare_decimal_validation_numbers(*value, lower) >= 0 &&
                   compare_decimal_validation_numbers(*value, upper) <= 0;
        }

        std::string_view op;
        for (const auto candidate : {std::string_view{"<="}, std::string_view{">="},
                                     std::string_view{"<>"}, std::string_view{"="},
                                     std::string_view{"<"}, std::string_view{">"}}) {
            if (expression_.substr(position_, candidate.size()) == candidate) {
                op = candidate;
                position_ += candidate.size();
                break;
            }
        }
        if (op.empty()) {
            unsupported_table_write(file_, table_.name,
                                    "Unsupported comparison in table validation rule");
        }
        const auto compare = [&](auto value, auto limit) {
            if (op == "<=") return value <= limit;
            if (op == ">=") return value >= limit;
            if (op == "<>") return value != limit;
            if (op == "=") return value == limit;
            if (op == "<") return value < limit;
            return value > limit;
        };
        if (integer_column) {
            const auto limit = parse_integer_literal();
            const auto value = column_index < row_.size()
                                   ? integer_value_for_validation(row_[column_index])
                                   : std::nullopt;
            return value ? compare(*value, limit) : false;
        }
        if (floating_column) {
            const auto limit = parse_floating_point_literal();
            const auto value = column_index < row_.size()
                                   ? floating_value_for_validation(row_[column_index])
                                   : std::nullopt;
            return value ? compare(*value, limit) : false;
        }
        const auto limit = parse_decimal_literal();
        const auto value = column_index < row_.size()
                               ? decimal_value_for_validation(row_[column_index])
                               : std::nullopt;
        if (!value) return false;
        const int order = compare_decimal_validation_numbers(*value, limit);
        if (op == "<=") return order <= 0;
        if (op == ">=") return order >= 0;
        if (op == "<>") return order != 0;
        if (op == "=") return order == 0;
        if (op == "<") return order < 0;
        return order > 0;
    }

    const PageFile& file_;
    const ReadableTableSchema& table_;
    const TableDefinition& definition_;
    const std::vector<Value>& row_;
    std::string_view expression_;
    std::size_t position_ = 0;
};

void validate_column_rules(const PageFile& file, const ReadableTableSchema& table,
                           const TableDefinition& definition, const std::vector<Value>& row) {
    for (std::size_t i = 0; i < row.size(); ++i) {
        const auto& column = definition.columns.at(i);
        if (!column.validation_rule) {
            continue;
        }
        auto rule = trim_expression(*column.validation_rule);
        if (rule.empty()) {
            continue;
        }
        if (rule.front() == '[') {
            const auto end = rule.find(']');
            const auto identifier = end == std::string_view::npos ? std::string_view{} : rule.substr(1, end - 1);
            if (end == std::string_view::npos ||
                !ascii_equal_ignore_case(identifier, column.name)) {
                unsupported_column_write(file, table, column, "Validation rule must reference the current column");
            }
            rule = trim_expression(rule.substr(end + 1));
        }
        const bool null_value = std::holds_alternative<std::monostate>(row[i]);
        std::string keyword(rule);
        for (auto& c : keyword) {
            if (c >= 'A' && c <= 'Z') {
                c = static_cast<char>(c - 'A' + 'a');
            }
        }
        const auto parse_integer_token = [](std::string_view& text) -> std::optional<std::int64_t> {
            text = trim_expression(text);
            if (!text.empty() && text.front() == '+') {
                text.remove_prefix(1);
                if (text.empty() || text.front() == '+' || text.front() == '-') {
                    return std::nullopt;
                }
            }
            if (text.empty()) {
                return std::nullopt;
            }
            std::int64_t value{};
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            if (parsed.ec != std::errc{} || parsed.ptr == text.data()) {
                return std::nullopt;
            }
            text.remove_prefix(static_cast<std::size_t>(parsed.ptr - text.data()));
            return value;
        };
        const auto integer_value = [&]() { return integer_value_for_validation(row[i]); };
        const bool integer_column = column.type >= 0x02 && column.type <= 0x04;
        const bool floating_column = column.type == 0x06 || column.type == 0x07;
        const bool money_column = column.type == 0x05;
        bool accepted = false;
        if (keyword == "is null" || keyword == "is not null") {
            accepted = null_value == (keyword == "is null");
        } else if (keyword.rfind("between", 0) == 0 && keyword.size() > 7 &&
                   (keyword[7] == ' ' || keyword[7] == '\t' || keyword[7] == '\r' || keyword[7] == '\n')) {
            if (!integer_column && !floating_column && !money_column) {
                unsupported_column_write(file, table, column,
                                         "BETWEEN validation requires a supported numeric column");
            }
            std::string_view bounds(keyword);
            bounds.remove_prefix(7);
            if (integer_column) {
                const auto lower = parse_integer_token(bounds);
                bounds = trim_expression(bounds);
                if (!lower || bounds.size() < 4 || bounds.substr(0, 3) != "and" ||
                    !(bounds[3] == ' ' || bounds[3] == '\t' || bounds[3] == '\r' || bounds[3] == '\n')) {
                    unsupported_column_write(file, table, column,
                                             "Expected integer bounds in BETWEEN validation rule");
                }
                bounds.remove_prefix(3);
                const auto upper = parse_integer_token(bounds);
                if (!upper || !trim_expression(bounds).empty()) {
                    unsupported_column_write(file, table, column,
                                             "Expected integer bounds in BETWEEN validation rule");
                }
                auto ordered_lower = *lower;
                auto ordered_upper = *upper;
                if (ordered_lower > ordered_upper) std::swap(ordered_lower, ordered_upper);
                if (const auto value = integer_value()) {
                    accepted = *value >= ordered_lower && *value <= ordered_upper;
                }
            } else if (floating_column) {
                const auto lower = parse_floating_validation_token(bounds);
                bounds = trim_expression(bounds);
                if (!lower || bounds.size() < 4 || bounds.substr(0, 3) != "and" ||
                    !(bounds[3] == ' ' || bounds[3] == '\t' || bounds[3] == '\r' || bounds[3] == '\n')) {
                    unsupported_column_write(file, table, column,
                                             "Expected finite numeric bounds in BETWEEN validation rule");
                }
                bounds.remove_prefix(3);
                const auto upper = parse_floating_validation_token(bounds);
                if (!upper || !trim_expression(bounds).empty()) {
                    unsupported_column_write(file, table, column,
                                             "Expected finite numeric bounds in BETWEEN validation rule");
                }
                auto ordered_lower = *lower;
                auto ordered_upper = *upper;
                if (ordered_lower > ordered_upper) std::swap(ordered_lower, ordered_upper);
                if (const auto value = floating_value_for_validation(row[i])) {
                    accepted = *value >= ordered_lower && *value <= ordered_upper;
                }
            } else {
                const auto lower = parse_decimal_validation_token(bounds);
                bounds = trim_expression(bounds);
                if (!lower || bounds.size() < 4 || bounds.substr(0, 3) != "and" ||
                    !(bounds[3] == ' ' || bounds[3] == '\t' || bounds[3] == '\r' || bounds[3] == '\n')) {
                    unsupported_column_write(file, table, column,
                                             "Expected finite decimal bounds in BETWEEN validation rule");
                }
                bounds.remove_prefix(3);
                const auto upper = parse_decimal_validation_token(bounds);
                if (!upper || !trim_expression(bounds).empty()) {
                    unsupported_column_write(file, table, column,
                                             "Expected finite decimal bounds in BETWEEN validation rule");
                }
                auto ordered_lower = *lower;
                auto ordered_upper = *upper;
                if (compare_decimal_validation_numbers(ordered_lower, ordered_upper) > 0) {
                    std::swap(ordered_lower, ordered_upper);
                }
                if (const auto value = decimal_value_for_validation(row[i])) {
                    accepted = compare_decimal_validation_numbers(*value, ordered_lower) >= 0 &&
                               compare_decimal_validation_numbers(*value, ordered_upper) <= 0;
                }
            }
        } else {
            constexpr std::string_view operators[]{"<=", ">=", "<>", "=", "<", ">"};
            const auto comparison = std::find_if(std::begin(operators), std::end(operators), [&](auto op) {
                return rule.substr(0, op.size()) == op;
            });
            if (comparison == std::end(operators) ||
                (!integer_column && !floating_column && !money_column)) {
                // Text and full-expression rules (Like, ="abc", <>, functions) go to the evaluator,
                // which resolves [Column] references against the row being validated.
                const auto resolve = [&](std::string_view name) -> Value {
                    for (std::size_t c = 0; c < definition.columns.size() && c < row.size(); ++c) {
                        if (ascii_equal_ignore_case(definition.columns[c].name, name)) {
                            return row[c];
                        }
                    }
                    // An unresolved reference (e.g. a bare token such as "Infinity") is an
                    // unsupported rule, not a NULL value.
                    throw std::invalid_argument("Validation rule references unknown column '" +
                                                std::string(name) + "'");
                };
                // A rule without a leading [Column] reference applies to the current column, so
                // qualify it with the column name before evaluation.
                std::string qualified;
                const auto& raw_rule = *column.validation_rule;
                const bool starts_with_reference =
                    trim_expression(raw_rule).empty() || trim_expression(raw_rule).front() == '[';
                if (starts_with_reference) {
                    qualified = raw_rule;
                } else {
                    qualified = "[" + column.name + "] " + raw_rule;
                }
                Value outcome;
                try {
                    outcome = evaluate_expression(qualified, resolve, current_iso8601());
                } catch (const std::invalid_argument& error) {
                    unsupported_column_write(file, table, column, error.what());
                }
                accepted = std::holds_alternative<bool>(outcome) ? std::get<bool>(outcome)
                                                                  : (!std::holds_alternative<std::monostate>(outcome));
            } else {
                    auto literal = rule.substr(comparison->size());
                const auto compare = [&](auto value, auto limit) {
                    if (*comparison == "<=") return value <= limit;
                    if (*comparison == ">=") return value >= limit;
                    if (*comparison == "<>") return value != limit;
                    if (*comparison == "=") return value == limit;
                    if (*comparison == "<") return value < limit;
                    return value > limit;
                };
                if (integer_column) {
                    const auto limit = parse_integer_token(literal);
                    if (!limit || !trim_expression(literal).empty()) {
                        unsupported_column_write(file, table, column, "Expected an integer validation operand");
                    }
                    if (const auto value = integer_value()) {
                        accepted = compare(*value, *limit);
                    }
                } else if (floating_column) {
                    const auto limit = parse_floating_validation_token(literal);
                    if (!limit || !trim_expression(literal).empty()) {
                        unsupported_column_write(file, table, column,
                                                 "Expected a finite numeric validation operand");
                    }
                    if (const auto value = floating_value_for_validation(row[i])) {
                        accepted = compare(*value, *limit);
                    }
                } else {
                    const auto limit = parse_decimal_validation_token(literal);
                    if (!limit || !trim_expression(literal).empty()) {
                        unsupported_column_write(file, table, column,
                                                 "Expected a finite decimal validation operand");
                    }
                    if (const auto value = decimal_value_for_validation(row[i])) {
                        const int order = compare_decimal_validation_numbers(*value, *limit);
                        if (*comparison == "<=") accepted = order <= 0;
                        if (*comparison == ">=") accepted = order >= 0;
                        if (*comparison == "<>") accepted = order != 0;
                        if (*comparison == "=") accepted = order == 0;
                        if (*comparison == "<") accepted = order < 0;
                        if (*comparison == ">") accepted = order > 0;
                    }
            }
            }
        }
        if (!accepted) {
            DatabaseErrorContext error;
            error.table_name = table.name;
            error.column_name = column.name;
            error.column_number = column.column_number;
            const auto message = column.validation_text ? trim_expression(*column.validation_text) : std::string_view{};
            throw DatabaseError(DatabaseErrorCode::constraint_violation,
                                message.empty() ? "Column validation rule failed" : std::string(message),
                                file.path(), table.definition_page_number, std::move(error));
        }
    }
}

void validate_table_rule(const PageFile& file, const ReadableTableSchema& table,
                         const TableDefinition& definition, const std::vector<Value>& row) {
    if (!definition.table_validation_rule) {
        return;
    }
    const auto rule = trim_expression(*definition.table_validation_rule);
    if (rule.empty()) {
        return;
    }
    if (!TableValidationParser(file, table, definition, row, rule).evaluate()) {
        DatabaseErrorContext error;
        error.table_name = table.name;
        const auto message = definition.table_validation_text
                                 ? trim_expression(*definition.table_validation_text)
                                 : std::string_view{};
        throw DatabaseError(DatabaseErrorCode::constraint_violation,
                            message.empty() ? "Table validation rule failed" : std::string(message),
                            file.path(), table.definition_page_number, std::move(error));
    }
}

}  // namespace rea_jackcess::detail

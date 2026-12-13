// Unit tests for the expression evaluator used by default values and validation rules.

#include "expression/expression.hpp"
#include "util/parse_float.hpp"

#include <cstdint>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <variant>

#include <rea_jackcess/value.hpp>

namespace {

using rea_jackcess::DateTimeValue;
using rea_jackcess::Value;
using rea_jackcess::detail::evaluate_expression;

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

template <typename T>
const T* as(const Value& v) { return std::get_if<T>(&v); }

std::map<std::string, Value> make_row() {
    return {{"Qty", std::int32_t{3}}, {"Price", 2.5}, {"Name", std::string("Widget")},
            {"Empty", std::monostate{}}};
}

rea_jackcess::detail::ColumnValueResolver resolver_for(const std::map<std::string, Value>& row) {
    return [&row](std::string_view name) -> Value {
        const auto it = row.find(std::string(name));
        return it == row.end() ? Value{std::monostate{}} : it->second;
    };
}

void expect_number(const std::string& expr, double expected) {
    const auto row = make_row();
    const Value v = evaluate_expression(expr, resolver_for(row), "2026-12-01T09:30");
    bool ok = false;
    if (auto* i = as<std::int32_t>(v)) ok = *i == expected;
    else if (auto* i = as<std::int64_t>(v)) ok = static_cast<double>(*i) == expected;
    else if (auto* d = as<double>(v)) ok = *d == expected;
    check(ok, expr + " => expected " + std::to_string(expected));
}

void expect_text(const std::string& expr, const std::string& expected) {
    const auto row = make_row();
    const Value v = evaluate_expression(expr, resolver_for(row), "2026-12-01T09:30");
    const auto* s = as<std::string>(v);
    check(s && *s == expected, expr + " => expected '" + expected + "'");
}

void expect_bool(const std::string& expr, bool expected) {
    const auto row = make_row();
    const Value v = evaluate_expression(expr, resolver_for(row), "2026-12-01T09:30");
    const auto* b = as<bool>(v);
    check(b && *b == expected, expr + " => expected " + (expected ? "TRUE" : "FALSE"));
}

void expect_null(const std::string& expr) {
    const auto row = make_row();
    const Value v = evaluate_expression(expr, resolver_for(row), "2026-12-01T09:30");
    check(std::holds_alternative<std::monostate>(v), expr + " => expected NULL");
}

void expect_error(const std::string& expr) {
    const auto row = make_row();
    bool threw = false;
    try {
        (void)evaluate_expression(expr, resolver_for(row), "2026-12-01T09:30");
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, expr + " => expected an error");
}

}  // namespace

int main() {
    using rea_jackcess::detail::parse_float;
    for (const std::string token : {" +1", "+1", ".", "1e9999"}) {
        double value = 42;
        const auto parsed = parse_float(token.data(), token.data() + token.size(), value);
        check(parsed.ec != std::errc{} && value == 42, "invalid decimal accepted: " + token);
    }
    {
        const std::string token = "-.25e2 AND";
        float value = 0;
        const auto parsed = parse_float(token.data(), token.data() + token.size(), value);
        check(parsed.ec == std::errc{} && parsed.ptr == token.data() + 6 && value == -25,
              "floating-point prefix or exponent parsed incorrectly");
    }
    // Arithmetic and precedence.
    expect_number("1 + 2 * 3", 7);
    expect_number("(1 + 2) * 3", 9);
    expect_number("10 - 4 - 3", 3);
    expect_number("100 / 4", 25);
    expect_number("-5 + 2", -3);
    expect_number("[Qty] * 2", 6);
    expect_number("[Price] * [Qty]", 7.5);
    // Text and concatenation.
    expect_text("\"FOO \" & \"BAR\"", "FOO BAR");
    expect_text("[Name] & \"!\"", "Widget!");
    expect_text("'it''s'", "it's");
    // Comparison.
    expect_bool("[Qty] > 2", true);
    expect_bool("[Qty] = 3", true);
    expect_bool("[Qty] <> 3", false);
    expect_bool("[Qty] >= 3", true);
    expect_bool("[Name] = \"Widget\"", true);
    expect_bool("[Name] < \"Z\"", true);
    // Logical.
    expect_bool("[Qty] > 1 And [Qty] < 5", true);
    expect_bool("[Qty] > 5 Or [Qty] = 3", true);
    expect_bool("Not ([Qty] = 3)", false);
    expect_bool("True Xor True", false);
    // NULL propagation.
    expect_null("[Empty] + 1");
    expect_null("[Empty] & \"x\"");
    expect_null("[Empty] = 1");
    expect_bool("[Empty] And False", false);
    expect_bool("[Empty] Or True", true);
    // Functions.
    expect_number("IIf([Qty] > 2, 10, 20)", 10);
    expect_number("NZ([Empty], 99)", 99);
    expect_number("NZ([Qty], 99)", 3);
    expect_bool("IsNull([Empty])", true);
    expect_bool("IsNull([Qty])", false);
    expect_text("UCase([Name])", "WIDGET");
    expect_text("LCase([Name])", "widget");
    expect_number("Len([Name])", 6);
    expect_text("Trim(\"  x  \")", "x");
    {
        const auto row = make_row();
        const Value v = evaluate_expression("Now()", resolver_for(row), "2026-12-01T09:30");
        const auto* d = as<DateTimeValue>(v);
        check(d && d->iso8601 == "2026-12-01T09:30", "Now() => expected the injected clock");
        const Value dv = evaluate_expression("Date()", resolver_for(row), "2026-12-01T09:30");
        const auto* dd = as<DateTimeValue>(dv);
        check(dd && dd->iso8601 == "2026-12-01", "Date() => expected the date only");
    }
    // Access default-value marker.
    expect_text("=\"FOO \" & \"BAR\"", "FOO BAR");
    // Errors.
    expect_error("1 / 0");
    expect_error("NoSuchFunction(1)");
    expect_error("\"unterminated");

    if (failures != 0) {
        std::cerr << failures << " expression check(s) failed\n";
        return 1;
    }
    std::cout << "expression tests passed\n";
    return 0;
}

#pragma once

#include "rea_jackcess/value.hpp"

#include <functional>
#include <string>
#include <string_view>

namespace rea_jackcess::detail {

// Resolves a bracketed column reference such as [Qty] to its value for the row being evaluated.
// Returning std::monostate means the column is NULL.
using ColumnValueResolver = std::function<Value(std::string_view column_name)>;

// Evaluates an Access-style expression over literals, the operators + - * / & = <> < > <= >=
// And Or Not, parentheses, and a small set of functions (IIf, Nz, UCase, LCase, Len, Trim,
// IsNull, Now). Column references `[Name]` resolve through `resolve` (pass an empty resolver for a
// context without columns). Returns a Value; unsupported syntax or functions throw
// std::invalid_argument with the offending expression in the message, and type mismatches throw
// DatabaseErrorCode::constraint_violation-equivalent std::invalid_argument for the caller to map.
// The expression may optionally start with '=' (Access default-value form), which is ignored.
Value evaluate_expression(std::string_view expression, const ColumnValueResolver& resolve,
                          std::string_view now_iso8601 = {});

}

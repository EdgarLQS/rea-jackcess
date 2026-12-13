#include "rea_jackcess/row.hpp"
#include <utility>

namespace rea_jackcess {

Row::Row(RowId id, std::vector<Value> values) : id_(id), values_(std::move(values)) {}

const RowId& Row::id() const noexcept {
    return id_;
}

std::size_t Row::size() const noexcept {
    return values_.size();
}

const std::vector<Value>& Row::values() const noexcept {
    return values_;
}

const Value& Row::at(std::size_t column_index) const {
    return values_.at(column_index);
}

}  // namespace rea_jackcess

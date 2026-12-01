#pragma once

#include "../catalog/row_reader.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include "rea_jackcess/value.hpp"

namespace rea_jackcess::detail {

using DecimalValue = rea_jackcess::DecimalValue;
using DateTimeValue = rea_jackcess::DateTimeValue;
using DateOutOfRangeValue = rea_jackcess::DateOutOfRangeValue;
using GuidValue = rea_jackcess::GuidValue;
using MemoValue = rea_jackcess::MemoValue;
using BlobValue = rea_jackcess::BlobValue;
using UnsupportedValue = rea_jackcess::UnsupportedValue;
using Jet4Value = rea_jackcess::Value;

// Converts a decimal text to the Jet4 currency (MONEY) storage value: a signed 64-bit
// integer scaled by four decimal places. Throws std::invalid_argument when the text is not
// a decimal number, has more than four non-zero decimal places, or exceeds the range.
std::int64_t jet4_money_scaled_value(std::string_view text);

// Converts canonical UUID text (braces optional) to the 16 bytes Jet4 stores, i.e. the first
// three fields little-endian and the remaining bytes in order. Throws std::invalid_argument for
// malformed text.
std::array<std::uint8_t, 16> jet4_guid_bytes(std::string_view text);

// Converts a decimal text to the 17 bytes Jet4 stores for a NUMERIC value: a sign byte (non-zero
// means negative) followed by the magnitude scaled to `scale` fractional digits as a 128-bit
// integer whose four 4-byte groups are stored little-endian within each group. Throws
// std::invalid_argument when the text is not a decimal number, has more non-zero fractional
// digits than `scale` (rounding would lose data), has more than `precision` significant digits,
// or does not fit in 128 bits.
std::array<std::uint8_t, 17> jet4_numeric_bytes(std::string_view text,
                                                std::uint8_t precision,
                                                std::uint8_t scale);

// Parses the ISO_LOCAL_DATE_TIME text the reader produces into the Access date serial Jet4
// stores. The seconds field and fraction are optional and either 'T' or a space may separate the
// date and time, so a decoded value can be written back unchanged. Returns nullopt and fills
// `error` when the text is not a valid date inside the Access range.
std::optional<double> jet4_date_serial(std::string_view text, std::string* error = nullptr);

// Reads the long-value payload for a MEMO/OLE column without interpreting its text encoding.
// Jet3 reuses it with code-page text decoding.
std::vector<std::uint8_t> read_long_value_bytes(const PageFile& file,
                                                const std::string& table_name,
                                                const EncodedTableRow& row,
                                                const ColumnDefinition& column);

// Decodes one Jet4/ACE column cell into a public Value. `row` provides the column's raw bytes as
// split by the row reader; `column` supplies the type. Decoder failures are reported through the
// caller's ErrorHandler where one is set.
Jet4Value decode_jet4_value(const PageFile& file,
                            const std::string& table_name,
                            const EncodedTableRow& row,
                            const ColumnDefinition& column);

// Encodes a DateTimeValue ISO-8601 string as the 42-byte ACE EXT_DATE_TIME cell
// ("<19 digit days since 0001-01-01>:<12 digit seconds of day><7 digit centi-microseconds>:7\0").
// Throws std::invalid_argument when the text cannot be parsed or exceeds the field widths.
std::vector<std::uint8_t> encode_extended_date_time(std::string_view iso8601);

// Decodes a 42-byte ACE EXT_DATE_TIME cell to ISO-8601 text, or nullopt when the cell is malformed.
std::optional<std::string> decode_extended_date_time(const std::vector<std::uint8_t>& bytes);

// Encodes an ISO-8601 string as a Jet4 SHORT_DATE_TIME Access date serial (days since 1899-12-30).
// Throws std::invalid_argument on unparseable or out-of-range text.
double encode_short_date_time_serial(std::string_view iso8601);

// Reads the decimal complex-value foreign key stored in a complex column cell, or nullopt when the
// cell is NULL. `table_name` and `column` are used for error context.
std::optional<std::int32_t> decode_jet4_complex_value_foreign_key(const PageFile& file,
                                                                  const std::string& table_name,
                                                                  const EncodedTableRow& row,
                                                                  const ColumnDefinition& column);

}

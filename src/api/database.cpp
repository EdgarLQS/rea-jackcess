#include "database_internal.hpp"
#include "catalog/system_catalog.hpp"
#include "format/jet_format.hpp"
#include "page/write_journal.hpp"
#include <stdexcept>
#include <utility>

namespace rea_jackcess {

Database::Database(std::shared_ptr<detail::DatabaseState> state) : state_(std::move(state)) {}

Database Database::open(const std::filesystem::path& path) {
    return open(path, DatabaseOpenMode::read_only);
}

Database Database::open(const std::filesystem::path& path, DatabaseOpenMode mode) {
    if (mode != DatabaseOpenMode::read_only && mode != DatabaseOpenMode::read_write) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Unknown database open mode",
                            path);
    }
    std::optional<detail::PageFileWriteLock> write_lock;
    if (mode == DatabaseOpenMode::read_write) {
        write_lock.emplace(detail::PageFileWriteLock::acquire(path));
    }
    if (detail::WriteJournal::pending(path)) {
        if (mode != DatabaseOpenMode::read_write) {
            throw DatabaseError(DatabaseErrorCode::io_error,
                                "A previous write did not finish; reopen the database read-write to roll it back",
                                path);
        }
        // The journal holds the pre-images of a batch that never reached a flush. Replaying it
        // restores the pages and removes pages the batch appended.
        detail::WriteJournal::recover(path);
    }
    auto file = detail::PageFile::open(path);
    file.require_decodable();
    if (mode == DatabaseOpenMode::read_write && file.encoded() && !file.has_codec()) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Read-write access to an encoded database requires a page codec that can encode",
                            path);
    }
    auto schema = detail::read_table_schema_catalog(file);
    return Database(std::make_shared<detail::DatabaseState>(std::move(file),
                                                            std::move(schema),
                                                            mode == DatabaseOpenMode::read_write,
                                                            std::move(write_lock)));
}

namespace {

void validate_options(const DatabaseOptions& options, const std::filesystem::path& path) {
    if (options.code_page && *options.code_page != 1252 && *options.code_page != 819 &&
        *options.code_page != 28591 && *options.code_page != 936 && *options.code_page != 1251 &&
        *options.code_page != 932) {
        throw DatabaseError(DatabaseErrorCode::unsupported_operation,
                            "Unsupported code page override: " + std::to_string(*options.code_page),
                            path);
    }
}

}  // namespace

Database Database::open(const std::filesystem::path& path, DatabaseOptions options) {
    validate_options(options, path);
    auto file = detail::PageFile::open(path, {options.code_page, options.page_codec});
    file.require_decodable();
    auto schema = detail::read_table_schema_catalog(file);
    return Database(std::make_shared<detail::DatabaseState>(std::move(file),
                                                            std::move(schema),
                                                            false,
                                                            std::nullopt));
}

Database Database::open(const std::vector<std::uint8_t>& bytes, DatabaseOptions options) {
    validate_options(options, std::filesystem::path("<memory>"));
    auto file = detail::PageFile::open(bytes, "<memory>", {options.code_page, options.page_codec});
    file.require_decodable();
    auto schema = detail::read_table_schema_catalog(file);
    return Database(std::make_shared<detail::DatabaseState>(std::move(file),
                                                            std::move(schema),
                                                            false,
                                                            std::nullopt));
}

Database Database::open(const std::vector<std::uint8_t>& bytes) {
    auto file = detail::PageFile::open(bytes);
    file.require_decodable();
    auto schema = detail::read_table_schema_catalog(file);
    return Database(std::make_shared<detail::DatabaseState>(std::move(file),
                                                            std::move(schema),
                                                            false,
                                                            std::nullopt));
}

const std::filesystem::path& Database::path() const {
    return checked_state(state_).file.path();
}

const FormatInfo& Database::format() const {
    return checked_state(state_).file.format();
}

FileFormat Database::file_format() const {
    return detail::identify_file_format(checked_state(state_).file);
}

const std::vector<DatabaseDiagnostic>& Database::diagnostics() const {
    return checked_state(state_).diagnostics;
}

std::vector<Table> Database::tables() const {
    const auto& state = checked_state(state_);
    std::vector<Table> tables;
    tables.reserve(state.schema.tables.size());
    for (std::size_t index = 0; index < state.schema.tables.size(); ++index) {
        auto table_state = std::make_shared<detail::TableState>();
        table_state->database = state_;
        table_state->schema_index = index;
        tables.push_back(Table(std::move(table_state)));
    }
    return tables;
}

}  // namespace rea_jackcess

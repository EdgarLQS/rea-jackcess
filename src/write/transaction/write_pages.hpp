#pragma once

#include "write/row/errors.hpp"
#include "page/page_writer.hpp"

namespace rea_jackcess::detail {

/// Runs the writer callback, flushes and refreshes the file. Rolls back local undo on failure.
/// The outer operation handles rollback when context already owns the undo log.
template <typename WriteOperation>
void write_pages_and_refresh(Jet4WriteContext& context,
                             const PageFile& file,
                             const std::string& table_name,
                             std::optional<std::uint64_t> row_number,
                             std::optional<std::uint64_t> page_number,
                             WriteOperation&& write_operation) {
    PageWriteUndo undo(file.path(), file.page_count(), file.format().page_size);
    try {
        {
            auto writer = PageFileWriter::open(file.path(), context.undo ? context.undo : &undo,
                                               context.file.page_codec());
            if (writer.page_count() != file.page_count()) {
                throw_table_error(DatabaseErrorCode::io_error,
                                  file,
                                  table_name,
                                  "Database page count changed before write pages were written",
                                  page_number);
            }
            std::forward<WriteOperation>(write_operation)(writer);
            writer.flush();
        }
        context.file = PageFile::open(file.path());
    } catch (...) {
        try {
            if (!context.undo) {
                undo.rollback();
            }
        } catch (...) {
            context.write_state_valid = false;
            throw;
        }
        try {
            throw;
        } catch (const DatabaseError& error) {
            rethrow_with_table_context(file, table_name, error, row_number);
        }
    }
}

}  // namespace rea_jackcess::detail

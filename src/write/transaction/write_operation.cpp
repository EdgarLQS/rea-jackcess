#include "page/page_writer.hpp"
#include "write/jet4_global_usage_map.hpp"
#include "write/jet4_row_writer.hpp"
#include "write/transaction/write_pages.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rea_jackcess::detail {

void run_jet4_write_operation(Jet4WriteContext& context, const std::function<void()>& operation) {
    std::lock_guard<std::recursive_mutex> lock(context.write_mutex);
    PageWriteUndo undo(context.file.path(), context.file.page_count(), context.file.format().page_size);
    std::vector<std::uint32_t> row_counts;
    row_counts.reserve(context.schema.tables.size());
    for (const auto& table : context.schema.tables) {
        row_counts.push_back(table.definition.row_count);
    }

    context.undo = &undo;
    try {
        operation();
        context.undo = nullptr;
    } catch (...) {
        context.undo = nullptr;
        if (undo.dirty()) {
            try {
                undo.rollback();
                context.file = PageFile::open(context.file.path());
                for (std::size_t i = 0; i < row_counts.size(); ++i) {
                    context.schema.tables[i].definition.row_count = row_counts[i];
                }
            } catch (...) {
                context.write_state_valid = false;
                throw;
            }
        }
        throw;
    }
}

void write_jet4_schema_pages(
    Jet4WriteContext& context, const PageFile& file, const std::string& table_name,
    const Jet4StagedPages& staged,
    const std::vector<std::pair<std::uint64_t, std::vector<std::uint8_t>>>& definitions) {
    write_pages_and_refresh(context, file, table_name, std::nullopt, std::nullopt,
                            [&](PageFileWriter& writer) {
        append_usage_bitmap_pages(writer, staged.pages, staged.appended);
        for (const auto& page : staged.pages) {
            if (page.first < file.page_count()) {
                writer.write_page(page.first, page.second);
            }
        }
        for (const auto& definition : definitions) {
            writer.write_page(definition.first, definition.second);
        }
    });
}

}  // namespace rea_jackcess::detail

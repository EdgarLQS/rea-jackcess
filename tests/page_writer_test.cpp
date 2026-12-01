#include "page/page_writer.hpp"

#include "rea_jackcess/database_file.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

void check(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() /
                ("rea-jackcess-page-writer-" + std::to_string(stamp));
        std::filesystem::create_directories(path_);
    }

    ~TemporaryDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    std::filesystem::path file(const std::string& name) const {
        return path_ / name;
    }

private:
    std::filesystem::path path_;
};

void write_database_header(const std::filesystem::path& path, std::uint8_t version, std::size_t page_size) {
    std::vector<std::uint8_t> bytes(page_size * 2, 0);
    constexpr std::string_view engine_name = "Standard Jet DB";
    for (std::size_t index = 0; index < engine_name.size(); ++index) {
        bytes[4 + index] = static_cast<std::uint8_t>(engine_name[index]);
    }
    bytes[20] = version;

    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    check(static_cast<bool>(output), "failed to write a database fixture");
}

template <typename Operation>
void expect_error(rea_jackcess::DatabaseErrorCode code, Operation operation) {
    try {
        operation();
    } catch (const rea_jackcess::DatabaseError& error) {
        check(error.code() == code, "database operation returned the wrong error code");
        return;
    }
    throw std::runtime_error("expected database operation to fail");
}

void test_existing_and_appended_pages(const TemporaryDirectory& directory) {
    using rea_jackcess::DatabaseErrorCode;
    using rea_jackcess::detail::PageFileWriter;

    const auto path = directory.file("jet4.mdb");
    write_database_header(path, 1, 4096);

    auto writer = PageFileWriter::open(path);
    check(writer.format().version == rea_jackcess::EngineVersion::jet4,
          "writer did not preserve the Jet4 format information");
    check(writer.page_count() == 2, "writer reported the wrong initial page count");

    bool invalid_size_rejected = false;
    try {
        writer.write_page(1, std::vector<std::uint8_t>(4095, 0x11));
    } catch (const std::invalid_argument&) {
        invalid_size_rejected = true;
    }
    check(invalid_size_rejected, "writer accepted a short page");
    expect_error(DatabaseErrorCode::page_out_of_range, [&] {
        writer.write_page(2, std::vector<std::uint8_t>(4096, 0x11));
    });

    const std::vector<std::uint8_t> replacement(4096, 0xa5);
    writer.write_page(1, replacement);
    const std::vector<std::uint8_t> appended(4096, 0xc3);
    check(writer.append_page(appended) == 2, "writer returned the wrong appended page number");
    check(writer.page_count() == 3, "writer did not advance the page count after append");
    writer.flush();

    auto database = rea_jackcess::DatabaseFile::open(path);
    check(database.page_count() == 3, "reopened database did not include the appended page");
    check(database.read_page(1) == replacement, "overwritten page did not persist");
    check(database.read_page(2) == appended, "appended page did not persist");
}

void test_rollback_across_writers(const TemporaryDirectory& directory) {
    using rea_jackcess::DatabaseErrorCode;
    using rea_jackcess::detail::PageFileWriter;
    using rea_jackcess::detail::PageWriteUndo;
    const auto path = directory.file("rollback.mdb");
    write_database_header(path, 1, 4096);
    PageWriteUndo undo(path, 2, 4096);
    const std::vector<std::uint8_t> first(4096, 0x11);
    const std::vector<std::uint8_t> second(4096, 0x22);
    {
        auto writer = PageFileWriter::open(path, &undo);
        writer.write_page(1, first);
        check(writer.append_page(first) == 2, "rollback fixture did not append a page");
        writer.flush();
    }
    {
        auto writer = PageFileWriter::open(path, &undo);
        writer.write_page(1, second);
        writer.write_page(2, second);
        expect_error(DatabaseErrorCode::page_out_of_range, [&] { writer.write_page(3, second); });
    }
    check(undo.dirty(), "page writes did not record undo state");
    undo.rollback();
    auto reopened = rea_jackcess::DatabaseFile::open(path);
    check(!undo.dirty() && reopened.page_count() == 2, "rollback did not discard appended pages");
    check(reopened.read_page(1) == std::vector<std::uint8_t>(4096, 0),
          "rollback did not restore the first before-image");
}

void test_unsupported_formats(const TemporaryDirectory& directory) {
    using rea_jackcess::DatabaseErrorCode;
    using rea_jackcess::detail::PageFileWriter;

    const auto path = directory.file("jet3.mdb");
    write_database_header(path, 0, 2048);
    expect_error(DatabaseErrorCode::unsupported_operation, [&] {
        auto writer = PageFileWriter::open(path);
        (void)writer;
    });

    const auto ace_path = directory.file("ace2007.accdb");
    write_database_header(ace_path, 2, 4096);
    {
        auto writer = PageFileWriter::open(ace_path);
        check(writer.format().version == rea_jackcess::EngineVersion::ace2007,
              "the page writer did not accept an ACE 4 KB header");
        check(writer.page_count() == 2, "the ACE page writer did not see both pages");
    }

    const auto unaligned_path = directory.file("unaligned.mdb");
    write_database_header(unaligned_path, 1, 4096);
    {
        std::ofstream output(unaligned_path, std::ios::binary | std::ios::app);
        output.put('\0');
        check(static_cast<bool>(output), "failed to write the unaligned database fixture");
    }
    expect_error(DatabaseErrorCode::corrupted_file, [&] {
        auto writer = PageFileWriter::open(unaligned_path);
        (void)writer;
    });
}

}

// A codec-bearing writer encodes pages 1 and above but never page zero.
class XorCodec final : public rea_jackcess::PageCodec {
public:
    void decode_page(std::uint8_t*, std::size_t, std::uint64_t) override {}
    void encode_page(std::uint8_t* page, std::size_t size, std::uint64_t page_number) override {
        ++calls;
        if (page_number == 0) {
            ++zero_calls;
        }
        for (std::size_t i = 0; i < size; ++i) {
            page[i] ^= 0x5a;
        }
    }
    int calls = 0;
    int zero_calls = 0;
};

void test_encoded_writes(const TemporaryDirectory& directory) {
    using rea_jackcess::detail::PageFileWriter;
    const auto path = directory.file("encoded.mdb");
    write_database_header(path, 1, 4096);
    auto codec = std::make_shared<XorCodec>();
    auto writer = PageFileWriter::open(path, nullptr, codec);
    std::vector<std::uint8_t> replacement(4096, 0xa5);
    writer.write_page(1, replacement);
    writer.flush();
    check(codec->calls == 1 && codec->zero_calls == 0, "writer did not encode exactly the non-zero page");
    // Reading the raw file shows the encoded byte, not the plaintext one.
    auto file = rea_jackcess::DatabaseFile::open(path);
    check(file.read_page(1)[0] == static_cast<std::uint8_t>(0xa5 ^ 0x5a),
          "the page was not encoded on disk");
    // Page zero is written raw (no codec call), which the header test relies on.
}

int main() {
    try {
        TemporaryDirectory directory;
        test_existing_and_appended_pages(directory);
        test_rollback_across_writers(directory);
        test_unsupported_formats(directory);
        test_encoded_writes(directory);
        std::cout << "page writer tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "page writer tests failed: " << error.what() << '\n';
        return 1;
    }
}

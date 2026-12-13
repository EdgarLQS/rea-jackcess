#include <rea_jackcess/database.hpp>
#include <filesystem>
#include <iostream>

int main(int argc, char** argv) try {
    if (argc != 2 || std::filesystem::exists(argv[1])) {
        std::cerr << "Usage: create_database <new-file.mdb>\n";
        return 2;
    }
    using namespace rea_jackcess;
    Database::create(argv[1], DatabaseFormat::v2003, {
        TableBuilder("People").add_column("Id", DataType::int32)
                              .add_column("Name", DataType::text)
                              .add_index(IndexBuilder("ById", "Id", true))
    });
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}

#include <rea_jackcess/database.hpp>
#include <cstdint>
#include <iostream>
#include <string>

int main(int argc, char** argv) try {
    if (argc != 2) {
        std::cerr << "Usage: edit_table <demo-copy.mdb>\n";
        return 2;
    }
    using namespace rea_jackcess;
    auto db = Database::open(argv[1], DatabaseOpenMode::read_write);
    for (auto& table : db.tables()) {
        if (table.is_user_table() && table.name() == "People") {
            const auto id = table.add_row({std::int32_t{1}, std::string("Ada")});
            table.update_row(id, {std::int32_t{1}, std::string("Ada Lovelace")});
            return 0;
        }
    }
    std::cerr << "People table missing. Run create_database first.\n";
    return 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}

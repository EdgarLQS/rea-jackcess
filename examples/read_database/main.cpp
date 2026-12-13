#include <rea_jackcess/database.hpp>
#include <cstddef>
#include <iostream>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: read_database <database-file>\n";
        return 2;
    }

    const auto db = rea_jackcess::Database::open(argv[1]);
    for (const auto& table : db.tables()) {
        if (!table.is_user_table()) {
            continue;
        }
        auto rows = table.rows();
        std::size_t count = 0;
        while (rows.next()) {
            ++count;
        }
        std::cout << table.name() << '\t' << count << '\n';
    }
}

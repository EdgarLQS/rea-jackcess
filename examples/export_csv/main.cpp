#include <rea_jackcess/csv.hpp>
#include <rea_jackcess/database.hpp>
#include <iostream>
#include <string_view>

int main(int argc, char** argv) try {
    if (argc != 3) {
        std::cerr << "Usage: export_csv <database-file> <table>\n";
        return 2;
    }
    const auto db = rea_jackcess::Database::open(argv[1]);
    for (const auto& table : db.tables()) {
        if (table.is_user_table() && table.name() == std::string_view(argv[2])) {
            rea_jackcess::CsvOptions options;
            options.header = true;
            rea_jackcess::export_table_csv(table, std::cout, options);
            return std::cout ? 0 : 1;
        }
    }
    std::cerr << "User table not found\n";
    return 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}

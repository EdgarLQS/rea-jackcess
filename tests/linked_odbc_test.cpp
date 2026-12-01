// Reads the linked-table catalog of the upstream ODBC-link sample: one ODBC link to dbo.Ordrar
// and one file link to linkeeTest.accdb. Verifies kind, target and connection text.

#include "rea_jackcess/database.hpp"

#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: linked_odbc_test <linkedOdbcV2007.accdb> <linkedV2007.accdb>\n";
        return 2;
    }
    try {
        {
            auto database = rea_jackcess::Database::open(argv[1]);
            const auto links = database.linked_tables();
            bool found = false;
            for (const auto& link : links) {
                if (link.name == "Ordrar") {
                    found = link.kind == rea_jackcess::LinkedTableKind::odbc &&
                            link.target_table == std::optional<std::string>{"dbo.Ordrar"} &&
                            link.connection_string && link.connection_string->find("DSN=Magnapinna") == 0;
                }
            }
            if (!found) {
                throw std::runtime_error("the ODBC link Ordrar was not read with its target and DSN");
            }
        }
        {
            auto database = rea_jackcess::Database::open(argv[2]);
            const auto links = database.linked_tables();
            bool found = false;
            for (const auto& link : links) {
                if (link.name == "Table2") {
                    found = link.kind == rea_jackcess::LinkedTableKind::file &&
                            link.target_table == std::optional<std::string>{"Table1"} &&
                            link.target_database && link.target_database->find("linkeeTest.accdb") != std::string::npos;
                }
            }
            if (!found) {
                throw std::runtime_error("the file link Table2 was not read with its target");
            }
        }
        std::cout << "linked catalog tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "linked catalog tests failed: " << error.what() << '\n';
        return 1;
    }
}

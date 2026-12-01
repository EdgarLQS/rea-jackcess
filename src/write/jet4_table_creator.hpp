#pragma once

#include "rea_jackcess/database_file.hpp"
#include "rea_jackcess/table.hpp"

#include <filesystem>

namespace rea_jackcess::detail {

class PageWriteUndo;

// Writes a new empty table described by `table` into the database file at `path`: table definition
// pages, empty index roots, usage maps and the MSysObjects catalog entry. `engine` must match the
// file's Jet4/ACE layout. Called by Database::create once per table against a staged database file,
// and by Database::create_table against an existing read-write database. When `undo` is given,
// every overwritten page's before-image is recorded so a failure can roll the file back.
void create_jet4_table(const std::filesystem::path& path,
                       EngineVersion engine,
                       const TableBuilder& table,
                       PageWriteUndo* undo = nullptr);

}

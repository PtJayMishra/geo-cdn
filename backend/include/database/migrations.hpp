#pragma once

#include <filesystem>
#include <vector>
#include <string>

#include "database/pool.hpp"

namespace cdn::database {

/// Brings the database up to date: runs the .sql files of `directory` that it has not
/// seen, in the order of their names, all in one transaction. Several servers may
/// start at once. Returns the names of those that were run. Throws std::runtime_error
/// if a migration that already ran has been changed since, or is missing.
std::vector<std::string> migrate(Pool& pool, const std::filesystem::path& directory);

}  // namespace cdn::database

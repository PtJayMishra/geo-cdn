#include "database/migrations.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>

#include "security/secrets.hpp"

namespace cdn::database {
namespace {

/// Line ends are made equal, because Git may change them.
std::string readScript(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (!file) {
        throw std::runtime_error("cannot read " + path.string());
    }
    std::erase(text, '\r');
    return text;
}

}  // namespace

std::vector<std::string> migrate(Pool& pool, const std::filesystem::path& directory) {
    std::map<std::string, std::string> scripts;  // Sorted by name.
    for (const auto& file : std::filesystem::directory_iterator(directory)) {
        if (file.path().extension() == ".sql") {
            scripts.emplace(file.path().stem().string(), readScript(file.path()));
        }
    }
    return pool.transact([&](pqxx::work& tx) {
        // Any number will do, as long as all servers use the same.
        tx.exec("SELECT pg_advisory_xact_lock(7236423764)");
        tx.exec("SET LOCAL statement_timeout = 0");
        tx.exec("CREATE TABLE IF NOT EXISTS schema_migrations ("
                "name text PRIMARY KEY, checksum text NOT NULL, "
                "applied_at timestamptz NOT NULL DEFAULT now())");
        std::vector<std::string> done;
        for (const auto& row : tx.exec("SELECT name, checksum FROM schema_migrations")) {
            const auto name = row[0].as<std::string>();
            const auto it = scripts.find(name);
            if (it == scripts.end() || security::fingerprint(it->second) != row[1].view()) {
                throw std::runtime_error("migration " + name +
                                         " has been changed or removed since it ran");
            }
            scripts.erase(it);
        }
        for (const auto& [name, script] : scripts) {
            tx.exec(script);
            tx.exec("INSERT INTO schema_migrations (name, checksum) VALUES ($1, $2)",
                    pqxx::params{name, security::fingerprint(script)});
            done.push_back(name);
        }
        return done;
    });
}

}  // namespace cdn::database

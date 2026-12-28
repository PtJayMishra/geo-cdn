#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <pqxx/pqxx>

#include "control/node_client.hpp"

namespace cdn::control {

/// What the nodes should be doing. Every change, also of an edge or an origin, makes a
/// new version; its number is what nodes report back.
///
/// `settings` has the parts "loadbalancer" (algorithm, health_check), "cache" (sizes and
/// default lifetime) and "delivery" (domains, compression, methods, headers, limits).
/// Edges, origins and cache policies have tables of their own.
struct Settings {
    std::int64_t version = 0;
    nlohmann::json settings;
};

/// The settings in force. Creates the first version, equal to the configuration files
/// that nodes are shipped with, if there is none.
[[nodiscard]] Settings loadSettings(pqxx::work& tx);

/// Makes everybody else who wants to change something wait until this transaction ends.
/// Call before reading what the change is based on.
void lockSettings(pqxx::work& tx);

/// Stores a new version and returns its number.
std::int64_t saveSettings(pqxx::work& tx, const nlohmann::json& settings,
                          std::optional<std::int64_t> userId, const std::string& comment);

/// Makes sure that the next version is higher than `version`. Needed if nodes know a
/// later one than the database, which happens after the database was lost.
void skipVersions(pqxx::work& tx, std::int64_t version);

/// The documents for PUT /cdn/config. Nothing if there is no edge, or no enabled origin.
[[nodiscard]] std::optional<nlohmann::json> routerDocument(pqxx::work& tx, const Settings& settings);
[[nodiscard]] std::optional<nlohmann::json> edgeDocument(pqxx::work& tx, const Settings& settings);

}  // namespace cdn::control

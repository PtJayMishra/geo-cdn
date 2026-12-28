#include "control/desired_state.hpp"

namespace cdn::control {

using nlohmann::json;

namespace {

/// The same values as in the shipped files in config/.
json firstSettings() {
    return {{"loadbalancer",
             {{"algorithm", "round_robin"},
              {"health_check", {{"enabled", true}, {"interval_ms", 1000}, {"timeout_ms", 1000},
                                {"unhealthy_after", 3}, {"healthy_after", 2}}}}},
            {"cache", {{"memory_bytes", 64 * 1024 * 1024}, {"disk_bytes", 1024 * 1024 * 1024},
                       {"max_object_bytes", 16 * 1024 * 1024}, {"default_ttl_seconds", nullptr}}},
            {"delivery",
             {{"domains", json::array()},
              {"compression", {{"gzip", true}, {"brotli", true}, {"min_bytes", 512}}},
              {"allowed_methods", {"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"}},
              {"response_headers", json::array()},
              {"redirect_to_https", false},
              {"rate_limit", {{"requests_per_second", 200}, {"burst", 400}}}}}};
}

json queryJson(pqxx::work& tx, const std::string& sql) {
    return json::parse(tx.exec(sql).one_row()[0].view());
}

}  // namespace

void lockSettings(pqxx::work& tx) { tx.exec("SELECT pg_advisory_xact_lock(7236423766)"); }

Settings loadSettings(pqxx::work& tx) {
    const std::string newest =
        "SELECT version, settings FROM cdn_configurations ORDER BY version DESC LIMIT 1";
    auto rows = tx.exec(newest);
    if (rows.empty()) {
        lockSettings(tx);
        rows = tx.exec(newest);  // Another server may have been faster.
        if (rows.empty()) {
            const auto first = firstSettings();
            return {saveSettings(tx, first, std::nullopt, "first start"), first};
        }
    }
    return {rows[0][0].as<std::int64_t>(), json::parse(rows[0][1].view())};
}

std::int64_t saveSettings(pqxx::work& tx, const json& settings, std::optional<std::int64_t> userId,
                          const std::string& comment) {
    return tx.exec("INSERT INTO cdn_configurations (settings, created_by, comment) "
                   "VALUES ($1::jsonb, $2, $3) RETURNING version",
                   pqxx::params{settings.dump(), userId, comment})
        .one_row()[0]
        .as<std::int64_t>();
}

void skipVersions(pqxx::work& tx, std::int64_t version) {
    tx.exec("SELECT setval(pg_get_serial_sequence('cdn_configurations', 'version'), $1)",
            pqxx::params{version});
}

std::optional<json> routerDocument(pqxx::work& tx, const Settings& current) {
    const auto edges = queryJson(
        tx, "SELECT coalesce(json_agg(json_build_object('name', name, 'host', host, 'port', port, "
            "'weight', weight, 'state', desired_state) ORDER BY id), '[]') FROM edge_nodes");
    if (edges.empty()) {
        return std::nullopt;
    }
    const auto& balancer = current.settings.at("loadbalancer");
    const auto& delivery = current.settings.at("delivery");
    return json{{"version", current.version},
                {"router",
                 {{"strategy", balancer.at("algorithm")},
                  {"health_check", balancer.at("health_check")},
                  {"edges", edges},
                  {"rate_limit", delivery.at("rate_limit")},
                  {"delivery", {{"domains", delivery.at("domains")},
                                {"allowed_methods", delivery.at("allowed_methods")},
                                {"response_headers", delivery.at("response_headers")},
                                {"redirect_to_https", delivery.at("redirect_to_https")}}}}}};
}

std::optional<json> edgeDocument(pqxx::work& tx, const Settings& current) {
    const auto origins = queryJson(
        tx, "SELECT coalesce(json_agg(json_build_object('name', name, 'host', host, 'port', port, "
            "'connect_timeout_ms', connect_timeout_ms, 'read_timeout_ms', read_timeout_ms) "
            "ORDER BY priority, id), '[]') FROM origin_servers WHERE enabled");
    if (origins.empty()) {
        return std::nullopt;
    }
    auto cache = current.settings.at("cache");
    cache["rules"] = queryJson(
        tx, "SELECT coalesce(json_agg(json_build_object('path_prefix', path_prefix, "
            "'edge_ttl_seconds', edge_ttl_seconds, 'browser_ttl_seconds', browser_ttl_seconds, "
            "'bypass', bypass) ORDER BY position), '[]') FROM cache_policies WHERE enabled");
    // Edges have one limit for all; that of the preferred origin counts.
    cache["stale_if_error_ms"] =
        tx.exec("SELECT stale_if_error_ms FROM origin_servers WHERE enabled "
                "ORDER BY priority, id LIMIT 1")
            .one_row()[0]
            .as<int>();
    return json{{"version", current.version},
                {"edge", {{"origins", origins},
                          {"cache", cache},
                          {"compression", current.settings.at("delivery").at("compression")}}}};
}

}  // namespace cdn::control

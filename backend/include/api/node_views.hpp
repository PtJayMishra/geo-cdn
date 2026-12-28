#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "api/routes.hpp"

namespace cdn::api {

/// What is known about a node at the moment.
struct NodeView {
    std::string state = "offline";     ///< online, degraded, offline, disabled, maintenance
    std::vector<std::string> reasons;  ///< Why it is not online.
    /// Its latest status and rates; null if it has not been heard of for 30 seconds.
    nlohmann::json live = nullptr;
    /// Percentile and hit ratio of the last minute; null without requests.
    nlohmann::json latencyP95Ms = nullptr;
    nlohmann::json hitRatio = nullptr;
};

/// All edges, by name.
[[nodiscard]] std::map<std::string, NodeView> viewEdges(const Services& services, pqxx::work& tx);

/// A router or an origin node that belongs to the installation.
[[nodiscard]] NodeView viewFixedNode(const Services& services, const std::string& name);

/// Origins as the edges experience them, by name.
[[nodiscard]] std::map<std::string, NodeView> viewOrigins(
    pqxx::work& tx, const std::map<std::string, NodeView>& edges);

/// Hits, including expired copies served during an outage, out of all requests that
/// could have been hits. Null if there were none.
[[nodiscard]] nlohmann::json hitRatioOf(std::int64_t hits, std::int64_t misses,
                                        std::int64_t revalidated, std::int64_t stale);

/// Percentile in ms from counts per bucket of monitoring::ServerStats; null if empty.
[[nodiscard]] nlohmann::json percentileOf(const std::vector<std::int64_t>& buckets, double q);

/// Reads "{1,2,3}".
[[nodiscard]] std::vector<std::int64_t> readArray(std::string_view text);

}  // namespace cdn::api

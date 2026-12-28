#include "api/node_views.hpp"

#include <algorithm>
#include <charconv>

#include "control/desired_state.hpp"
#include "control/reconciler.hpp"
#include "monitoring/server_stats.hpp"

namespace cdn::api {

using nlohmann::json;

namespace {

/// Below this many requests a few errors say nothing.
constexpr std::int64_t kMinRequestsForErrorRate = 20;
constexpr double kMaxErrorRate = 0.05;

json liveOf(database::Redis& redis, const std::string& name) {
    const auto stored = redis.get("node:" + name);
    return stored ? json::parse(*stored) : json(nullptr);
}

struct LastMinute {
    std::int64_t requests = 0;
    std::int64_t errors = 0;
    std::vector<std::int64_t> buckets;
    json hitRatio;
};

std::map<std::string, LastMinute> lastMinute(pqxx::work& tx) {
    std::map<std::string, LastMinute> figures;
    for (const auto& row :
         tx.exec("SELECT node_name, sum(requests), (sum_arrays(by_status_class))[5], "
                 "sum_arrays(latency_buckets), sum(cache_hits), sum(cache_misses), "
                 "sum(cache_revalidated), sum(cache_stale) FROM traffic_metrics "
                 "WHERE resolution_s = 10 AND bucket_start > now() - interval '1 minute' "
                 "GROUP BY node_name")) {
        figures.emplace(row[0].as<std::string>(),
                        LastMinute{row[1].as<std::int64_t>(), row[2].as<std::int64_t>(),
                                   readArray(row[3].view()),
                                   hitRatioOf(row[4].as<std::int64_t>(), row[5].as<std::int64_t>(),
                                              row[6].as<std::int64_t>(), row[7].as<std::int64_t>())});
    }
    return figures;
}

}  // namespace

std::vector<std::int64_t> readArray(std::string_view text) {
    std::vector<std::int64_t> values;
    const char* at = text.data();
    const char* const end = at + text.size();
    while (at != end) {
        std::int64_t value = 0;
        const auto [next, error] = std::from_chars(at, end, value);
        if (error == std::errc{}) {
            values.push_back(value);
            at = next;
        } else {
            ++at;
        }
    }
    return values;
}

json hitRatioOf(std::int64_t hits, std::int64_t misses, std::int64_t revalidated,
                std::int64_t stale) {
    const auto eligible = hits + misses + revalidated + stale;
    return eligible == 0
               ? json(nullptr)
               : json(static_cast<double>(hits + stale) / static_cast<double>(eligible));
}

json percentileOf(const std::vector<std::int64_t>& buckets, double q) {
    monitoring::ServerStats::Snapshot snapshot;
    for (std::size_t i = 0; i < std::min(buckets.size(), snapshot.buckets.size()); ++i) {
        snapshot.buckets[i] = static_cast<std::uint64_t>(buckets[i]);
        snapshot.requests += snapshot.buckets[i];
    }
    return snapshot.requests == 0 ? json(nullptr) : json(snapshot.quantile(q) * 1000);
}

std::map<std::string, NodeView> viewEdges(const Services& services, pqxx::work& tx) {
    const auto minute = lastMinute(tx);
    const auto settings = control::loadSettings(tx);
    // Nodes get a new version within a second; before that, it is no problem.
    const bool settled = tx.exec("SELECT created_at < now() - interval '15 seconds' FROM "
                                 "cdn_configurations WHERE version = $1",
                                 pqxx::params{settings.version})
                             .one_row()[0]
                             .as<bool>();
    // The router decides who gets requests, so its opinion counts.
    std::map<std::string, bool> healthyForRouter;
    for (const auto& node : services.fixedNodes) {
        if (node.role != "router") {
            continue;
        }
        const auto live = liveOf(services.redis, node.name);
        if (!live.is_null() && live["status"].contains("edges")) {
            for (const auto& edge : live["status"]["edges"]) {
                healthyForRouter[edge.at("name").get<std::string>()] = edge.at("healthy").get<bool>();
            }
        }
    }

    std::map<std::string, NodeView> views;
    for (const auto& row : tx.exec("SELECT name, desired_state FROM edge_nodes")) {
        const auto name = row[0].as<std::string>();
        const auto desired = row[1].as<std::string>();
        NodeView view;
        view.live = liveOf(services.redis, name);
        if (const auto it = minute.find(name); it != minute.end()) {
            view.latencyP95Ms = percentileOf(it->second.buckets, 0.95);
            view.hitRatio = it->second.hitRatio;
        }
        const auto healthy = healthyForRouter.find(name);
        if (desired != "enabled") {
            view.state = desired;
        } else if (view.live.is_null()) {
            view.reasons.emplace_back("the API server cannot reach it");
        } else if (healthy != healthyForRouter.end() && !healthy->second) {
            view.reasons.emplace_back("the health check of the router fails");
        } else {
            const auto& status = view.live["status"];
            if (settled && status.value("config_version", std::int64_t{0}) != settings.version) {
                const auto problem = services.redis.get(control::Reconciler::problemKey(name));
                view.reasons.push_back("does not have the current settings" +
                                       (problem ? ": " + *problem : ""));
            }
            for (const auto& origin : status.value("origins", json::array())) {
                if (!origin.at("working").get<bool>()) {
                    view.reasons.push_back("cannot reach the origin " +
                                           origin.at("name").get<std::string>());
                }
            }
            if (const auto it = minute.find(name);
                it != minute.end() && it->second.requests >= kMinRequestsForErrorRate &&
                static_cast<double>(it->second.errors) >
                    kMaxErrorRate * static_cast<double>(it->second.requests)) {
                view.reasons.emplace_back("over 5% of its answers are errors");
            }
            view.state = view.reasons.empty() ? "online" : "degraded";
        }
        views.emplace(name, std::move(view));
    }
    return views;
}

NodeView viewFixedNode(const Services& services, const std::string& name) {
    NodeView view;
    view.live = liveOf(services.redis, name);
    if (view.live.is_null()) {
        view.reasons.emplace_back("the API server cannot reach it");
    } else {
        view.state = "online";
    }
    return view;
}

std::map<std::string, NodeView> viewOrigins(pqxx::work& tx,
                                            const std::map<std::string, NodeView>& edges) {
    std::map<std::string, NodeView> views;
    for (const auto& row : tx.exec("SELECT name, enabled FROM origin_servers")) {
        const auto name = row[0].as<std::string>();
        NodeView view;
        int working = 0;
        for (const auto& [edge, state] : edges) {
            if (state.live.is_null()) {
                continue;
            }
            for (const auto& origin : state.live["status"].value("origins", json::array())) {
                if (origin.at("name") != name) {
                    continue;
                }
                if (origin.at("working").get<bool>()) {
                    ++working;
                } else {
                    view.reasons.push_back(edge + " cannot reach it");
                }
            }
        }
        if (!row[1].as<bool>()) {
            view.state = "disabled";
            view.reasons.clear();
        } else if (working > 0) {
            view.state = view.reasons.empty() ? "online" : "degraded";
        } else if (view.reasons.empty()) {
            view.reasons.emplace_back("no edge has reported about it yet");
        }
        views.emplace(name, std::move(view));
    }
    return views;
}

}  // namespace cdn::api

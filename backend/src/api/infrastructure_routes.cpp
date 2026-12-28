#include <algorithm>
#include <chrono>
#include <cstdint>
#include <future>
#include <utility>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/use_future.hpp>

#include "api/input.hpp"
#include "api/lists.hpp"
#include "api/node_views.hpp"
#include "api/routes.hpp"
#include "common/config.hpp"
#include "control/desired_state.hpp"
#include "control/reconciler.hpp"
#include "network/upstream_client.hpp"

namespace cdn::api {
namespace {

using network::http::status;
using network::http::verb;
using nlohmann::json;

constexpr std::int64_t kMaxTimeoutMs = 3'600'000;

/// Names appear in configuration files and headers of the nodes.
std::string readName(Input& input) {
    auto name = input.text("name", 1, 64);
    if (name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") !=
        std::string::npos) {
        input.problem("name", "may contain only letters, digits, '.', '_' and '-'");
    }
    return name;
}

/// Saves the current settings under a new version, because something they are combined
/// with has changed.
void newVersion(pqxx::work& tx, const Call& call, const std::string& comment) {
    control::saveSettings(tx, control::loadSettings(tx).settings, call.user().userId, comment);
}

/// Refuses a change that is based on settings that somebody else has replaced since.
control::Settings settingsForChange(pqxx::work& tx, std::int64_t basedOn) {
    control::lockSettings(tx);
    auto current = control::loadSettings(tx);
    if (current.version != basedOn) {
        throw conflict("somebody else has changed the settings meanwhile; load them again");
    }
    return current;
}

// ------------------------------------------------------------------------ edges

json edgeJson(const pqxx::row& row, const NodeView& view) {
    json current = nullptr;
    if (!view.live.is_null()) {
        const auto rates = view.live.value("rates", json::object());
        const auto& node = view.live["status"];
        current = {{"cpu_percent", rates.value("cpu_percent", json(nullptr))},
                   {"memory_bytes", node.at("process").at("memory_bytes")},
                   {"uptime_seconds", node.at("uptime_seconds")},
                   {"requests_per_second", rates.value("requests_per_second", 0.0)},
                   {"sent_bytes_per_second", rates.value("sent_bytes_per_second", 0.0)},
                   {"latency_p95_ms", view.latencyP95Ms},
                   {"hit_ratio", view.hitRatio}};
    }
    auto edge = json::parse(row[0].view());
    edge["state"] = view.state;
    edge["reasons"] = view.reasons;
    edge["current"] = std::move(current);
    return edge;
}

json readEdges(const Services& services, pqxx::work& tx, std::optional<std::int64_t> id) {
    const auto views = viewEdges(services, tx);
    json edges = json::array();
    for (const auto& row :
         tx.exec("SELECT json_build_object('id', id, 'name', name, 'host', host, 'port', port, "
                 "'region', region, 'weight', weight, 'desired_state', desired_state, "
                 "'created_at', created_at), name FROM edge_nodes "
                 "WHERE $1::bigint IS NULL OR id = $1 ORDER BY id",
                 pqxx::params{id})) {
        edges.push_back(edgeJson(row, views.at(row[1].as<std::string>())));
    }
    if (id && edges.empty()) {
        throw notFound("this edge");
    }
    return id ? edges[0] : edges;
}

struct EdgeInput {
    std::string name;
    std::string host;
    std::int64_t port;
    std::string region;
    std::int64_t weight;
    std::string state;
};

EdgeInput readEdge(const Call& call) {
    Input input(call.request.body(), {"name", "host", "port", "region", "weight", "desired_state"});
    EdgeInput edge{readName(input),
                   input.host("host"),
                   input.integer("port", 1, 65'535),
                   input.text("region", 0, 64),
                   input.integer("weight", 1, 100),
                   input.oneOf("desired_state", {"enabled", "disabled", "maintenance"})};
    input.finish();
    return edge;
}

/// Somebody has to answer visitors.
void requireOne(pqxx::work& tx, const std::string& table, const std::string& condition,
                const std::string& message) {
    if (tx.exec("SELECT count(*) FROM " + table + " WHERE " + condition).one_row()[0].as<int>() == 0) {
        throw conflict(message);
    }
}

constexpr const char* kLastEdge = "at least one edge must stay enabled";
constexpr const char* kLastOrigin = "at least one origin must stay enabled";
constexpr const char* kTaken = "there is already one with this name or address";

Answer createEdge(const Services& services, Call& call) {
    const auto edge = readEdge(call);
    try {
        const auto created = services.database.transact([&](pqxx::work& tx) {
            control::lockSettings(tx);
            const auto id =
                tx.exec("INSERT INTO edge_nodes (name, host, port, region, weight, desired_state) "
                        "VALUES ($1, $2, $3, $4, $5, $6) RETURNING id",
                        pqxx::params{edge.name, edge.host, edge.port, edge.region, edge.weight,
                                     edge.state})
                    .one_row()[0]
                    .as<std::int64_t>();
            newVersion(tx, call, "edge " + edge.name + " added");
            audit(tx, call, "edge.create", "edge " + edge.name, true,
                  json::parse(call.request.body()));
            return readEdges(services, tx, id);
        });
        services.changed();
        return {status::created, created};
    } catch (const pqxx::unique_violation&) {
        throw conflict(kTaken);
    }
}

Answer changeEdge(const Services& services, Call& call) {
    const auto id = call.id();
    const auto edge = readEdge(call);
    try {
        const auto changed = services.database.transact([&](pqxx::work& tx) {
            control::lockSettings(tx);
            const auto before = readEdges(services, tx, id);
            tx.exec("UPDATE edge_nodes SET name = $2, host = $3, port = $4, region = $5, "
                    "weight = $6, desired_state = $7, updated_at = now() WHERE id = $1",
                    pqxx::params{id, edge.name, edge.host, edge.port, edge.region, edge.weight,
                                 edge.state});
            requireOne(tx, "edge_nodes", "desired_state = 'enabled'", kLastEdge);
            newVersion(tx, call, "edge " + edge.name + " changed");
            json old;
            for (const auto* field : {"name", "host", "port", "region", "weight", "desired_state"}) {
                old[field] = before[field];
            }
            audit(tx, call, "edge.update", "edge " + edge.name, true,
                  {{"before", old}, {"after", json::parse(call.request.body())}});
            return readEdges(services, tx, id);
        });
        services.changed();
        return {status::ok, changed};
    } catch (const pqxx::unique_violation&) {
        throw conflict(kTaken);
    }
}

Answer deleteEdge(const Services& services, Call& call) {
    const auto id = call.id();
    services.database.transact([&](pqxx::work& tx) {
        control::lockSettings(tx);
        const auto rows =
            tx.exec("DELETE FROM edge_nodes WHERE id = $1 RETURNING name", pqxx::params{id});
        if (rows.empty()) {
            throw notFound("this edge");
        }
        const auto name = rows[0][0].as<std::string>();
        requireOne(tx, "edge_nodes", "desired_state = 'enabled'", kLastEdge);
        newVersion(tx, call, "edge " + name + " removed");
        audit(tx, call, "edge.delete", "edge " + name);
    });
    services.changed();
    return {status::no_content, nullptr};
}

constexpr const char* kEventJson =
    "json_build_object('id', id, 'at', at, 'node', node_name, 'kind', kind, 'detail', detail)";

Answer edgeHealth(const Services& services, Call& call) {
    const auto id = call.id();
    return services.database.transact([&](pqxx::work& tx) {
        const auto edge = readEdges(services, tx, id);
        const auto events = tx.exec(
            std::string("SELECT coalesce(json_agg(e), '[]') FROM (SELECT ") + kEventJson +
                " AS e FROM node_events WHERE node_name = $1 ORDER BY id DESC LIMIT 50) AS latest",
            pqxx::params{edge["name"].get<std::string>()});
        return Answer{status::ok, {{"state", edge["state"]}, {"reasons", edge["reasons"]},
                                   {"events", json::parse(events.one_row()[0].view())}}};
    });
}

// ---------------------------------------------------------------------- origins

json readOrigins(const Services& services, pqxx::work& tx, std::optional<std::int64_t> id) {
    const auto views = viewOrigins(tx, viewEdges(services, tx));
    json origins = json::array();
    for (const auto& row : tx.exec(
             "SELECT json_build_object('id', id, 'name', name, 'host', host, 'port', port, "
             "'priority', priority, 'enabled', enabled, 'connect_timeout_ms', connect_timeout_ms, "
             "'read_timeout_ms', read_timeout_ms, 'stale_if_error_ms', stale_if_error_ms, "
             "'created_at', created_at, "
             "'requests_last_hour', (SELECT coalesce(sum(requests), 0) FROM origin_metrics "
             "  WHERE origin_name = o.name AND bucket_start > now() - interval '1 hour'), "
             "'failures_last_hour', (SELECT coalesce(sum(failures), 0) FROM origin_metrics "
             "  WHERE origin_name = o.name AND bucket_start > now() - interval '1 hour')), name "
             "FROM origin_servers o WHERE $1::bigint IS NULL OR id = $1 ORDER BY priority, id",
             pqxx::params{id})) {
        auto origin = json::parse(row[0].view());
        origin["state"] = views.at(row[1].as<std::string>()).state;
        origins.push_back(std::move(origin));
    }
    if (id && origins.empty()) {
        throw notFound("this origin");
    }
    return id ? origins[0] : origins;
}

pqxx::params readOrigin(const Call& call, std::int64_t id, std::string& name) {
    Input input(call.request.body(), {"name", "host", "port", "priority", "enabled",
                                      "connect_timeout_ms", "read_timeout_ms", "stale_if_error_ms"});
    name = readName(input);
    pqxx::params values{id,
                        name,
                        input.host("host"),
                        input.integer("port", 1, 65'535),
                        input.integer("priority", 0, 1000),
                        input.boolean("enabled"),
                        input.integer("connect_timeout_ms", 1, kMaxTimeoutMs),
                        input.integer("read_timeout_ms", 1, kMaxTimeoutMs),
                        input.integer("stale_if_error_ms", 1, kMaxTimeoutMs)};
    input.finish();
    return values;
}

Answer saveOrigin(const Services& services, Call& call, bool isNew) {
    std::string name;
    const auto id = isNew ? std::int64_t{0} : call.id();
    const auto values = readOrigin(call, id, name);
    try {
        const auto saved = services.database.transact([&](pqxx::work& tx) {
            control::lockSettings(tx);
            const auto rows = tx.exec(
                isNew ? "INSERT INTO origin_servers (name, host, port, priority, enabled, "
                        "connect_timeout_ms, read_timeout_ms, stale_if_error_ms) "
                        "SELECT $2, $3, $4::int, $5::int, $6::boolean, $7::int, $8::int, $9::int "
                        "WHERE $1::bigint = 0 RETURNING id"
                      : "UPDATE origin_servers SET name = $2, host = $3, port = $4, priority = $5, "
                        "enabled = $6, connect_timeout_ms = $7, read_timeout_ms = $8, "
                        "stale_if_error_ms = $9, updated_at = now() WHERE id = $1 RETURNING id",
                values);
            if (rows.empty()) {
                throw notFound("this origin");
            }
            requireOne(tx, "origin_servers", "enabled", kLastOrigin);
            newVersion(tx, call, "origin " + name + (isNew ? " added" : " changed"));
            audit(tx, call, isNew ? "origin.create" : "origin.update", "origin " + name, true,
                  json::parse(call.request.body()));
            return readOrigins(services, tx, rows[0][0].as<std::int64_t>());
        });
        services.changed();
        return {isNew ? status::created : status::ok, saved};
    } catch (const pqxx::unique_violation&) {
        throw conflict(kTaken);
    }
}

Answer deleteOrigin(const Services& services, Call& call) {
    const auto id = call.id();
    services.database.transact([&](pqxx::work& tx) {
        control::lockSettings(tx);
        const auto rows =
            tx.exec("DELETE FROM origin_servers WHERE id = $1 RETURNING name", pqxx::params{id});
        if (rows.empty()) {
            throw notFound("this origin");
        }
        const auto name = rows[0][0].as<std::string>();
        requireOne(tx, "origin_servers", "enabled", kLastOrigin);
        newVersion(tx, call, "origin " + name + " removed");
        audit(tx, call, "origin.delete", "origin " + name);
    });
    services.changed();
    return {status::no_content, nullptr};
}

/// Asks the origin for its start page, without the admin token: it may belong to
/// somebody else.
Answer testOrigin(const Services& services, Call& call) {
    const auto id = call.id();
    common::UpstreamConfig upstream;
    std::string name;
    services.database.transact([&](pqxx::work& tx) {
        const auto rows = tx.exec("SELECT name, host, port, connect_timeout_ms, read_timeout_ms "
                                  "FROM origin_servers WHERE id = $1",
                                  pqxx::params{id});
        if (rows.empty()) {
            throw notFound("this origin");
        }
        name = rows[0][0].as<std::string>();
        upstream.host = rows[0][1].as<std::string>();
        upstream.port = rows[0][2].as<std::uint16_t>();
        // Somebody is waiting for the answer.
        const auto limited = [&](int column) {
            return std::chrono::milliseconds{std::min(rows[0][column].as<int>(), 10'000)};
        };
        upstream.connectTimeout = limited(3);
        upstream.readTimeout = limited(4);
        audit(tx, call, "origin.test", "origin " + name);
    });

    const auto started = std::chrono::steady_clock::now();
    json code = nullptr;
    json problem = nullptr;
    boost::asio::io_context io;
    try {
        // Connects to the address that was checked, and not to whatever the name stands
        // for a moment later.
        boost::asio::ip::tcp::resolver resolver(io);
        const auto found = resolver.resolve(upstream.host, std::to_string(upstream.port));
        const auto address = found.begin()->endpoint().address().to_string();
        if (isForbiddenAddress(address)) {
            throw std::runtime_error("the name stands for an address that is not allowed");
        }
        network::Request request{verb::get, "/", 11};
        request.set(network::http::field::host, upstream.host + ":" + std::to_string(upstream.port));
        upstream.host = address;
        // Kept until the end: the coroutine works on it and does not own it.
        const auto client = network::UpstreamClient::create(io, upstream);
        auto answer = boost::asio::co_spawn(io, client->send(std::move(request)),
                                            boost::asio::use_future);
        io.run();
        code = answer.get().head.result_int();
    } catch (const std::exception& error) {
        problem = error.what();
    }
    const std::chrono::duration<double, std::milli> elapsed =
        std::chrono::steady_clock::now() - started;
    return {status::ok, {{"reachable", problem.is_null()},
                         {"status", code},
                         {"duration_ms", elapsed.count()},
                         {"error", problem}}};
}

// ---------------------------------------------------------------- load balancer

json balancerJson(pqxx::work& tx, const control::Settings& current) {
    auto config = current.settings.at("loadbalancer");
    config["version"] = current.version;
    config["weights"] =
        json::parse(tx.exec("SELECT coalesce(json_agg(json_build_object('edge_id', id, 'weight', "
                            "weight) ORDER BY id), '[]') FROM edge_nodes")
                        .one_row()[0]
                        .view());
    return config;
}

Answer changeBalancer(const Services& services, Call& call) {
    Input input(call.request.body(), {"version", "algorithm", "weights", "health_check"});
    const auto basedOn = input.integer("version", 1, INT64_MAX);
    const auto algorithm =
        input.oneOf("algorithm", {"round_robin", "least_connections", "weighted"});
    auto check = Input::inside(input.raw("health_check"),
                {"enabled", "interval_ms", "timeout_ms", "unhealthy_after", "healthy_after"});
    const json healthCheck{{"enabled", check.boolean("enabled")},
                           {"interval_ms", check.integer("interval_ms", 100, kMaxTimeoutMs)},
                           {"timeout_ms", check.integer("timeout_ms", 1, kMaxTimeoutMs)},
                           {"unhealthy_after", check.integer("unhealthy_after", 1, 1000)},
                           {"healthy_after", check.integer("healthy_after", 1, 1000)}};
    input.include("health_check", check);
    std::vector<std::pair<std::int64_t, std::int64_t>> weights;
    if (!input.raw("weights").is_array()) {
        input.problem("weights", "must be a list");
    } else {
        for (const auto& item : input.raw("weights")) {
            auto entry = Input::inside(item, {"edge_id", "weight"});
            weights.emplace_back(entry.integer("edge_id", 1, INT64_MAX),
                                 entry.integer("weight", 1, 100));
            input.include("weights", entry);
        }
    }
    input.finish();

    const auto saved = services.database.transact([&](pqxx::work& tx) {
        auto current = settingsForChange(tx, basedOn);
        for (const auto& [edge, weight] : weights) {
            if (tx.exec("UPDATE edge_nodes SET weight = $2, updated_at = now() WHERE id = $1",
                        pqxx::params{edge, weight})
                    .affected_rows() == 0) {
                throw invalid({{"weights", "contains an edge that does not exist"}});
            }
        }
        const auto before = current.settings["loadbalancer"];
        current.settings["loadbalancer"] = {{"algorithm", algorithm}, {"health_check", healthCheck}};
        current.version =
            control::saveSettings(tx, current.settings, call.user().userId, "routing changed");
        audit(tx, call, "loadbalancer.update", "", true,
              {{"before", before}, {"after", json::parse(call.request.body())}});
        return balancerJson(tx, current);
    });
    services.changed();
    return {status::ok, saved};
}

Answer listEvents(const Services& services, Call& call) {
    ApiError::Fields problems;
    const auto limit = readLimit(call, problems);
    const auto cursor = call.query.number("cursor", 0);
    if (!cursor) {
        problems.emplace("cursor", "is not valid");
    }
    if (!problems.empty()) {
        throw invalid(std::move(problems));
    }
    return services.database.transact([&](pqxx::work& tx) {
        Answer answer{status::ok, json::array(), std::optional<std::string>{}};
        for (const auto& row : tx.exec(std::string("SELECT ") + kEventJson +
                                           " FROM node_events WHERE $1 = 0 OR id < $1 "
                                           "ORDER BY id DESC LIMIT $2",
                                       pqxx::params{static_cast<std::int64_t>(*cursor), limit + 1})) {
            if (std::cmp_equal(answer.data.size(), limit)) {
                answer.nextCursor = answer.data.back()["id"].dump();
                break;
            }
            answer.data.push_back(json::parse(row[0].view()));
        }
        return answer;
    });
}

// ---------------------------------------------------------------- configuration

json deliveryJson(const control::Settings& current) {
    auto config = current.settings.at("delivery");
    config["version"] = current.version;
    return config;
}

Answer changeDelivery(const Services& services, Call& call) {
    Input input(call.request.body(), {"version", "domains", "compression", "allowed_methods",
                                      "response_headers", "redirect_to_https", "rate_limit"});
    const auto basedOn = input.integer("version", 1, INT64_MAX);
    json delivery;
    delivery["redirect_to_https"] = input.boolean("redirect_to_https");
    delivery["allowed_methods"] = input.subsetOf(
        "allowed_methods", {"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"});
    auto compression = Input::inside(input.raw("compression"), {"gzip", "brotli", "min_bytes"});
    delivery["compression"] = {{"gzip", compression.boolean("gzip")},
                               {"brotli", compression.boolean("brotli")},
                               {"min_bytes", compression.integer("min_bytes", 1, 4 * 1024 * 1024)}};
    input.include("compression", compression);
    auto limit = Input::inside(input.raw("rate_limit"), {"requests_per_second", "burst"});
    delivery["rate_limit"] = {
        {"requests_per_second", limit.integer("requests_per_second", 0, 1'000'000)},
        {"burst", limit.integer("burst", 1, 1'000'000)}};
    input.include("rate_limit", limit);
    delivery["domains"] = input.raw("domains");
    delivery["response_headers"] = input.raw("response_headers");
    input.finish();
    // Domains and headers are checked by the same code that the router uses, so that it
    // cannot refuse later what is accepted here.
    try {
        const json section{{"edges", {{{"name", "x"}, {"host", "x"}, {"port", 1}}}},
                           {"delivery", {{"domains", delivery["domains"]},
                                         {"response_headers", delivery["response_headers"]}}}};
        static_cast<void>(common::parseRouterSettings(section));
    } catch (const common::ConfigError& error) {
        const std::string message = error.what();
        throw invalid({{message.find("domains") != std::string::npos ? "domains"
                                                                     : "response_headers",
                        message}});
    }

    const auto saved = services.database.transact([&](pqxx::work& tx) {
        auto current = settingsForChange(tx, basedOn);
        const auto before = current.settings["delivery"];
        current.settings["delivery"] = delivery;
        current.version =
            control::saveSettings(tx, current.settings, call.user().userId, "configuration changed");
        audit(tx, call, "config.update", "", true, {{"before", before}, {"after", delivery}});
        return deliveryJson(current);
    });
    services.changed();
    return {status::ok, saved};
}

Answer rollout(const Services& services, Call&) {
    return services.database.transact([&](pqxx::work& tx) {
        const auto current = control::loadSettings(tx);
        std::vector<std::string> names;
        for (const auto& node : services.fixedNodes) {
            if (node.role == "router") {
                names.push_back(node.name);
            }
        }
        for (const auto& row : tx.exec("SELECT name FROM edge_nodes ORDER BY id")) {
            names.push_back(row[0].as<std::string>());
        }
        json nodes = json::array();
        for (const auto& name : names) {
            const auto live = services.redis.get("node:" + name);
            const auto problem = services.redis.get(control::Reconciler::problemKey(name));
            json version = nullptr;
            if (live) {
                version = json::parse(*live)["status"].value("config_version", json(nullptr));
            }
            nodes.push_back({{"name", name},
                             {"version", version},
                             {"error", problem ? json(*problem) : json(nullptr)}});
        }
        return Answer{status::ok, {{"version", current.version}, {"nodes", nodes}}};
    });
}

}  // namespace

json describeEdges(const Services& services, pqxx::work& tx) {
    return readEdges(services, tx, std::nullopt);
}

void addInfrastructureRoutes(Router& router, const Services& services) {
    const auto with = [&](Answer (*route)(const Services&, Call&)) {
        return [services, route](Call& call) { return route(services, call); };
    };
    const auto see = Access::needs("nodes.read");
    const auto change = Access::needs("nodes.write");
    router.add(verb::get, "/api/edges", see, [services](Call&) {
        return Answer{status::ok, services.database.transact([&](pqxx::work& tx) {
                          return readEdges(services, tx, std::nullopt);
                      })};
    });
    router.add(verb::post, "/api/edges", change, with(createEdge));
    router.add(verb::get, "/api/edges/{id}", see, [services](Call& call) {
        return Answer{status::ok, services.database.transact([&](pqxx::work& tx) {
                          return readEdges(services, tx, call.id());
                      })};
    });
    router.add(verb::put, "/api/edges/{id}", change, with(changeEdge));
    router.add(verb::delete_, "/api/edges/{id}", change, with(deleteEdge));
    router.add(verb::get, "/api/edges/{id}/health", see, with(edgeHealth));

    router.add(verb::get, "/api/origins", see, [services](Call&) {
        return Answer{status::ok, services.database.transact([&](pqxx::work& tx) {
                          return readOrigins(services, tx, std::nullopt);
                      })};
    });
    router.add(verb::post, "/api/origins", change,
               [services](Call& call) { return saveOrigin(services, call, true); });
    router.add(verb::put, "/api/origins/{id}", change,
               [services](Call& call) { return saveOrigin(services, call, false); });
    router.add(verb::delete_, "/api/origins/{id}", change, with(deleteOrigin));
    router.add(verb::post, "/api/origins/{id}/test", change, with(testOrigin));

    const auto seeConfig = Access::needs("config.read");
    const auto changeConfig = Access::needs("config.write");
    router.add(verb::get, "/api/loadbalancer/config", seeConfig, [services](Call&) {
        return Answer{status::ok, services.database.transact([](pqxx::work& tx) {
                          return balancerJson(tx, control::loadSettings(tx));
                      })};
    });
    router.add(verb::put, "/api/loadbalancer/config", changeConfig, with(changeBalancer));
    router.add(verb::get, "/api/loadbalancer/events", see, with(listEvents));
    router.add(verb::get, "/api/config", seeConfig, [services](Call&) {
        return Answer{status::ok, services.database.transact([](pqxx::work& tx) {
                          return deliveryJson(control::loadSettings(tx));
                      })};
    });
    router.add(verb::put, "/api/config", changeConfig, with(changeDelivery));
    router.add(verb::get, "/api/config/rollout", seeConfig, with(rollout));
}

}  // namespace cdn::api

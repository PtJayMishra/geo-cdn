#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <utility>

#include "api/input.hpp"
#include "api/lists.hpp"
#include "api/node_views.hpp"
#include "api/routes.hpp"
#include "cache/cache_entry.hpp"
#include "control/desired_state.hpp"

namespace cdn::api {
namespace {

using network::http::status;
using network::http::verb;
using nlohmann::json;

constexpr std::int64_t kYear = 31'536'000;
constexpr std::int64_t kMaxTierBytes = std::int64_t{1} << 40;

/// The figures of one edge, or of several added up.
class CacheFigures {
public:
    void add(const json& cache) {
        const auto number = [&](const char* name) { return cache.value(name, std::int64_t{0}); };
        for (const auto* name : {"memory_bytes", "memory_limit_bytes", "disk_bytes", "disk_limit_bytes"}) {
            sizes_[name] = sizes_.value(name, std::int64_t{0}) + number(name);
        }
        // Nearly everything in memory is on disk too.
        objects_ += std::max(number("memory_entries"), number("disk_entries"));
        hits_ += number("hit");
        misses_ += number("miss");
        revalidated_ += number("revalidated");
        stale_ += number("stale");
        bypassed_ += number("bypass");
    }

    [[nodiscard]] json describe() const {
        auto figures = sizes_;
        for (const auto* name : {"memory_bytes", "memory_limit_bytes", "disk_bytes", "disk_limit_bytes"}) {
            figures.emplace(name, 0);
        }
        figures.update({{"objects", objects_},
                        {"hits", hits_},
                        {"misses", misses_},
                        {"revalidated", revalidated_},
                        {"stale", stale_},
                        {"bypassed", bypassed_},
                        {"hit_ratio", hitRatioOf(hits_, misses_, revalidated_, stale_)}});
        return figures;
    }

private:
    json sizes_ = json::object();
    std::int64_t objects_ = 0;
    std::int64_t hits_ = 0;
    std::int64_t misses_ = 0;
    std::int64_t revalidated_ = 0;
    std::int64_t stale_ = 0;
    std::int64_t bypassed_ = 0;
};

Answer cacheStats(const Services& services, Call&) {
    const auto names = services.database.transact([](pqxx::work& tx) {
        std::vector<std::string> list;
        for (const auto& row : tx.exec("SELECT name FROM edge_nodes ORDER BY id")) {
            list.push_back(row[0].as<std::string>());
        }
        return list;
    });
    CacheFigures total;
    json edges = json::array();
    for (const auto& name : names) {
        const auto live = services.redis.get("node:" + name);
        const auto node = live ? json::parse(*live)["status"] : json::object();
        json figures = nullptr;
        if (node.contains("cache")) {
            CacheFigures own;
            own.add(node["cache"]);
            total.add(node["cache"]);
            figures = own.describe();
        }
        edges.push_back({{"name", name}, {"stats", figures}});
    }
    return {status::ok, {{"total", total.describe()}, {"edges", edges}}};
}

std::string percentEncoded(const std::string& text) {
    constexpr std::string_view digits = "0123456789ABCDEF";
    std::string result;
    for (const unsigned char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            result += static_cast<char>(c);
        } else {
            result += '%';
            result += digits[c >> 4];
            result += digits[c & 15];
        }
    }
    return result;
}

Answer cacheObjects(const Services& services, Call& call) {
    ApiError::Fields problems;
    const auto limit = readLimit(call, problems);
    const auto edge = call.query.number("edge_id", 0);
    if (!edge || *edge == 0) {
        problems.emplace("edge_id", "is required");
    }
    const auto prefix = call.query.text("prefix");
    if (prefix.size() > 2048) {
        problems.emplace("prefix", "is too long");
    }
    if (!problems.empty()) {
        throw invalid(std::move(problems));
    }
    const auto address = services.database.transact([&](pqxx::work& tx) {
        const auto rows = tx.exec("SELECT host, port FROM edge_nodes WHERE id = $1",
                                  pqxx::params{static_cast<std::int64_t>(*edge)});
        if (rows.empty()) {
            throw notFound("this edge");
        }
        return control::NodeAddress{rows[0][0].as<std::string>(), rows[0][1].as<std::uint16_t>()};
    });
    const auto answer = services.nodes
                            ->send(address, verb::get,
                                   "/cdn/cache/objects?limit=" + std::to_string(limit) + "&prefix=" +
                                       percentEncoded(prefix) + "&after=" +
                                       percentEncoded(call.query.text("cursor")))
                            .get();
    const auto found = json::parse(answer.body, nullptr, false);
    if (answer.status != 200 || !found.is_object()) {
        throw unavailable("the edge does not answer");
    }
    Answer result{status::ok, found.at("objects"), std::optional<std::string>{}};
    for (auto& object : result.data) {
        object["stored_at"] = isoTime(object.at("stored_at").get<std::int64_t>());
        object["expires_at"] = isoTime(object.at("expires_at").get<std::int64_t>());
    }
    if (found.at("more").get<bool>()) {
        result.nextCursor = result.data.back().at("url").get<std::string>();
    }
    return result;
}

// --------------------------------------------------------------------- settings

json cacheConfigJson(pqxx::work& tx, const control::Settings& current) {
    auto config = current.settings.at("cache");
    config["version"] = current.version;
    config["policies"] = json::parse(
        tx.exec("SELECT coalesce(json_agg(json_build_object('name', name, 'path_prefix', "
                "path_prefix, 'edge_ttl_seconds', edge_ttl_seconds, 'browser_ttl_seconds', "
                "browser_ttl_seconds, 'bypass', bypass, 'enabled', enabled) ORDER BY position), "
                "'[]') FROM cache_policies")
            .one_row()[0]
            .view());
    return config;
}

struct Policy {
    std::string name;
    std::string prefix;
    std::optional<std::int64_t> edgeTtl;
    std::optional<std::int64_t> browserTtl;
    bool bypass;
    bool enabled;
};

Answer changeCacheConfig(const Services& services, Call& call) {
    Input input(call.request.body(), {"version", "memory_bytes", "disk_bytes", "max_object_bytes",
                                      "default_ttl_seconds", "policies"});
    const auto basedOn = input.integer("version", 1, INT64_MAX);
    json cache{{"memory_bytes", input.integer("memory_bytes", 0, kMaxTierBytes)},
               {"disk_bytes", input.integer("disk_bytes", 0, kMaxTierBytes)},
               {"max_object_bytes", input.integer("max_object_bytes", 0, 1 << 30)}};
    const auto ttl = input.optionalInteger("default_ttl_seconds", 0, kYear);
    cache["default_ttl_seconds"] = ttl ? json(*ttl) : json(nullptr);
    std::vector<Policy> policies;
    const auto& list = input.raw("policies");
    if (!list.is_array() || list.size() > 100) {
        input.problem("policies", "must be a list of up to 100 policies");
    } else {
        for (const auto& item : list) {
            auto policy = Input::inside(item, {"name", "path_prefix", "edge_ttl_seconds", "browser_ttl_seconds",
                                "bypass", "enabled"});
            policies.push_back({policy.text("name", 1, 100), policy.text("path_prefix", 1, 1024),
                                policy.optionalInteger("edge_ttl_seconds", 0, kYear),
                                policy.optionalInteger("browser_ttl_seconds", 0, kYear),
                                policy.boolean("bypass"), policy.boolean("enabled")});
            if (!policies.back().prefix.starts_with('/')) {
                policy.problem("path_prefix", "must begin with /");
            }
            input.include("policies[" + std::to_string(policies.size() - 1) + "]", policy);
        }
    }
    input.finish();
    try {
        const auto saved = services.database.transact([&](pqxx::work& tx) {
            control::lockSettings(tx);
            auto current = control::loadSettings(tx);
            if (current.version != basedOn) {
                throw conflict("somebody else has changed the settings meanwhile; load them again");
            }
            const auto before = cacheConfigJson(tx, current);
            tx.exec("DELETE FROM cache_policies");
            int position = 0;
            for (const auto& policy : policies) {
                tx.exec("INSERT INTO cache_policies (name, position, path_prefix, edge_ttl_seconds, "
                        "browser_ttl_seconds, bypass, enabled) VALUES ($1, $2, $3, $4, $5, $6, $7)",
                        pqxx::params{policy.name, ++position, policy.prefix, policy.edgeTtl,
                                     policy.browserTtl, policy.bypass, policy.enabled});
            }
            current.settings["cache"] = cache;
            current.version = control::saveSettings(tx, current.settings, call.user().userId,
                                                    "cache settings changed");
            const auto after = cacheConfigJson(tx, current);
            audit(tx, call, "cache.update", "", true, {{"before", before}, {"after", after}});
            return after;
        });
        services.changed();
        return {status::ok, saved};
    } catch (const pqxx::unique_violation&) {
        throw invalid({{"policies", "two policies have the same name"}});
    }
}

// ----------------------------------------------------------------------- purges

constexpr const char* kPurgeJson =
    "json_build_object('id', o.id, 'kind', o.kind, 'target', o.target, 'requested_by', "
    "(SELECT email FROM users WHERE id = o.requested_by), 'created_at', o.created_at, "
    "'deliveries', (SELECT coalesce(json_agg(json_build_object('edge', e.name, 'delivered_at', "
    "d.delivered_at, 'error', d.last_error) ORDER BY e.id), '[]') FROM purge_deliveries d "
    "JOIN edge_nodes e ON e.id = d.edge_id WHERE d.order_id = o.id))";

Answer orderPurge(const Services& services, Call& call, const std::string& kind,
                  const std::optional<std::string>& target) {
    const auto order = services.database.transact([&](pqxx::work& tx) {
        const auto id = tx.exec("INSERT INTO purge_orders (kind, target, requested_by) "
                                "VALUES ($1, $2, $3) RETURNING id",
                                pqxx::params{kind, target, call.user().userId})
                            .one_row()[0]
                            .as<std::int64_t>();
        tx.exec("INSERT INTO purge_deliveries (order_id, edge_id) SELECT $1, id FROM edge_nodes",
                pqxx::params{id});
        audit(tx, call, "cache.purge", target ? kind + " " + *target : kind);
        return json::parse(tx.exec(std::string("SELECT ") + kPurgeJson +
                                       " FROM purge_orders o WHERE o.id = $1",
                                   pqxx::params{id})
                               .one_row()[0]
                               .view());
    });
    services.changed();
    return {status::accepted, order};
}

Answer listPurges(const Services& services, Call& call) {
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
        for (const auto& row : tx.exec(std::string("SELECT ") + kPurgeJson +
                                           " FROM purge_orders o WHERE $1 = 0 OR o.id < $1 "
                                           "ORDER BY o.id DESC LIMIT $2",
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

}  // namespace

std::string isoTime(std::int64_t seconds) {
    const std::chrono::sys_seconds time{std::chrono::seconds{seconds}};
    const auto day = std::chrono::floor<std::chrono::days>(time);
    const std::chrono::year_month_day date{day};
    const std::chrono::hh_mm_ss clock{time - day};
    char text[32];
    std::snprintf(text, sizeof(text), "%04d-%02u-%02uT%02d:%02d:%02dZ", static_cast<int>(date.year()),
                  static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
                  static_cast<int>(clock.hours().count()), static_cast<int>(clock.minutes().count()),
                  static_cast<int>(clock.seconds().count()));
    return text;
}

void addCacheRoutes(Router& router, const Services& services) {
    const auto with = [&](Answer (*route)(const Services&, Call&)) {
        return [services, route](Call& call) { return route(services, call); };
    };
    const auto see = Access::needs("cache.read");
    const auto purge = Access::needs("cache.purge");
    router.add(verb::get, "/api/cache/stats", see, with(cacheStats));
    router.add(verb::get, "/api/cache/objects", see, with(cacheObjects));
    router.add(verb::get, "/api/cache/config", Access::needs("config.read"), [services](Call&) {
        return Answer{status::ok, services.database.transact([](pqxx::work& tx) {
                          return cacheConfigJson(tx, control::loadSettings(tx));
                      })};
    });
    router.add(verb::put, "/api/cache/config", Access::needs("config.write"), with(changeCacheConfig));
    router.add(verb::post, "/api/cache/purge/url", purge, [services](Call& call) {
        Input input(call.request.body(), {"url"});
        const auto url = input.text("url", 1, 4096);
        // Checked by the code that the edges use to find the entry.
        if (!url.empty() && !cache::cacheKeyForUrl(url)) {
            input.problem("url", "must be complete, such as http://example.com/page");
        }
        input.finish();
        return orderPurge(services, call, "url", url);
    });
    router.add(verb::post, "/api/cache/purge/path", purge, [services](Call& call) {
        Input input(call.request.body(), {"path"});
        const auto path = input.text("path", 1, 4096);
        if (!path.empty() && !path.starts_with('/')) {
            input.problem("path", "must begin with /");
        }
        input.finish();
        return orderPurge(services, call, "path", path);
    });
    router.add(verb::post, "/api/cache/purge/all", purge, [services](Call& call) {
        Input input(call.request.body(), {"confirm"});
        if (!input.boolean("confirm")) {
            input.problem("confirm", "must be true");
        }
        input.finish();
        return orderPurge(services, call, "all", std::nullopt);
    });
    router.add(verb::get, "/api/cache/purges", see, with(listPurges));
}

}  // namespace cdn::api

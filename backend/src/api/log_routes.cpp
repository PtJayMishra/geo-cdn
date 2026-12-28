#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <map>
#include <utility>

#include "api/lists.hpp"
#include "api/node_views.hpp"
#include "api/routes.hpp"

namespace cdn::api {
namespace {

using network::http::status;
using network::http::verb;
using nlohmann::json;

/// Position in a log. Many entries can have the same time, so it takes all columns of
/// the key: "<microseconds>~<node>~<start>~<number>". Node names contain no '~'.
struct Cursor {
    std::int64_t at = INT64_MAX;
    std::string node = "";
    std::int64_t start = 0;
    std::int64_t seq = 0;
};

Cursor readCursor(const Call& call, ApiError::Fields& problems) {
    const auto text = call.query.text("cursor");
    Cursor cursor;
    if (text.empty()) {
        return cursor;
    }
    std::array<std::string, 4> parts;
    std::string_view rest = text;
    for (auto& part : parts) {
        part = rest.substr(0, rest.find('~'));
        rest.remove_prefix(std::min(part.size() + 1, rest.size()));
    }
    const auto number = [](const std::string& digits, std::int64_t& value) {
        const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        return error == std::errc{} && end == digits.data() + digits.size();
    };
    cursor.node = parts[1];
    if (!rest.empty() || !number(parts[0], cursor.at) || !number(parts[2], cursor.start) ||
        !number(parts[3], cursor.seq) || cursor.node.find('\0') != std::string::npos) {
        problems.emplace("cursor", "is not valid");
    }
    return cursor;
}

/// Runs `sql`, whose columns are the JSON of an entry and the cursor behind it.
Answer listEntries(const Services& services, const std::string& sql, const pqxx::params& values,
                   std::int64_t limit) {
    try {
        return services.database.transact([&](pqxx::work& tx) {
            Answer answer{status::ok, json::array(), std::optional<std::string>{}};
            std::string last;
            for (const auto& row : tx.exec(sql, values)) {
                if (std::cmp_equal(answer.data.size(), limit)) {
                    answer.nextCursor = last;
                    break;
                }
                answer.data.push_back(json::parse(row[0].view()));
                last = row[1].as<std::string>();
            }
            return answer;
        });
    } catch (const pqxx::data_exception&) {
        throw invalidTime();
    }
}

/// Conditions that both logs share, for the parameters $1 to $9: from, to, node, search,
/// limit and the cursor.
std::string commonConditions(const std::string& searched) {
    return " WHERE at >= coalesce($1::timestamptz, coalesce($2::timestamptz, now()) - "
           "interval '1 hour') AND at < coalesce($2::timestamptz, 'infinity') "
           "AND ($3::text IS NULL OR node_name = $3) AND " + searched + " ILIKE $4 "
           "AND ($6::bigint = 9223372036854775807 OR (at, node_name, start_id, seq) < "
           "('epoch'::timestamptz + $6 * interval '1 microsecond', $7::text, $8::bigint, $9::bigint)) ";
}

const std::string kCursorColumn =
    "(extract(epoch FROM at) * 1000000)::bigint || '~' || node_name || '~' || start_id || '~' || seq";
const std::string kOrder = " ORDER BY at DESC, node_name DESC, start_id DESC, seq DESC LIMIT $5";

Answer accessLog(const Services& services, Call& call) {
    ApiError::Fields problems;
    const auto limit = readLimit(call, problems);
    const auto search = readSearch(call, problems);
    const auto cursor = readCursor(call, problems);
    int lowest = 100;
    int highest = 599;
    if (const auto code = call.query.text("status"); !code.empty()) {
        const bool isDigit = code.size() == 3 && code[0] >= '1' && code[0] <= '5';
        if (isDigit && code.ends_with("xx")) {
            lowest = (code[0] - '0') * 100;
            highest = lowest + 99;
        } else if (isDigit && code.find_first_not_of("0123456789") == std::string::npos) {
            lowest = highest = std::stoi(code);
        } else {
            problems.emplace("status", "must be a status such as 404 or a class such as 4xx");
        }
    }
    const auto result = readOptional(call, "cache_result");
    if (result && *result != "HIT" && *result != "MISS" && *result != "REVALIDATED" &&
        *result != "STALE" && *result != "BYPASS") {
        problems.emplace("cache_result", "must be HIT, MISS, REVALIDATED, STALE or BYPASS");
    }
    if (!problems.empty()) {
        throw invalid(std::move(problems));
    }
    return listEntries(
        services,
        "SELECT json_build_object('at', at, 'node', node_name, 'client', host(client), 'method', "
        "method, 'url', url, 'status', status, 'sent_bytes', sent_bytes, 'duration_ms', "
        "duration_ms, 'cache_result', cache_result), " + kCursorColumn + " FROM access_logs" +
            commonConditions("url") + "AND status BETWEEN $10 AND $11 "
            "AND ($12::text IS NULL OR cache_result = $12)" + kOrder,
        pqxx::params{readOptional(call, "from"), readOptional(call, "to"), readOptional(call, "node"),
                     search, limit + 1, cursor.at, cursor.node, cursor.start, cursor.seq, lowest,
                     highest, result},
        limit);
}

Router::Route eventLog(const Services& services, const std::optional<std::string>& category) {
    return [services, category](Call& call) {
        ApiError::Fields problems;
        const auto limit = readLimit(call, problems);
        const auto search = readSearch(call, problems);
        const auto cursor = readCursor(call, problems);
        const auto level = call.query.text("level");
        // The levels from the wanted one upwards.
        const std::string levels = level.empty() || level == "info" ? "{info,warning,error,critical}"
                                   : level == "warning"             ? "{warning,error,critical}"
                                   : level == "error"               ? "{error,critical}"
                                   : level == "critical"            ? "{critical}"
                                                                    : "";
        if (levels.empty()) {
            problems.emplace("level", "must be info, warning, error or critical");
        }
        if (!problems.empty()) {
            throw invalid(std::move(problems));
        }
        return listEntries(
            services,
            "SELECT json_build_object('at', at, 'node', node_name, 'level', level, 'category', "
            "category, 'message', message), " + kCursorColumn + " FROM error_logs" +
                commonConditions("message") + "AND level = ANY ($10::text[]) "
                "AND ($11::text IS NULL OR category = $11)" + kOrder,
            pqxx::params{readOptional(call, "from"), readOptional(call, "to"),
                         readOptional(call, "node"), search, limit + 1, cursor.at, cursor.node,
                         cursor.start, cursor.seq, levels, category},
            limit);
    };
}

// ----------------------------------------------------------------------- system

Answer systemStatus(const Services& services, Call&) {
    return services.database.transact([&](pqxx::work& tx) {
        json parts = json::array();
        const auto add = [&](const std::string& name, const std::string& kind, const NodeView& view) {
            std::string detail;
            for (const auto& reason : view.reasons) {
                detail += (detail.empty() ? "" : "; ") + reason;
            }
            parts.push_back({{"name", name}, {"kind", kind}, {"state", view.state}, {"detail", detail}});
        };
        // That this is being answered shows that these three work.
        for (const auto& [name, kind] : std::map<std::string, std::string>{
                 {"API server", "api"}, {"PostgreSQL", "database"}, {"Redis", "redis"}}) {
            parts.push_back({{"name", name}, {"kind", kind}, {"state", "online"}, {"detail", ""}});
        }
        for (const auto& node : services.fixedNodes) {
            if (node.role == "router") {
                add(node.name, "router", viewFixedNode(services, node.name));
            }
        }
        const auto edges = viewEdges(services, tx);
        for (const auto& [name, view] : edges) {
            add(name, "edge", view);
        }
        for (const auto& [name, view] : viewOrigins(tx, edges)) {
            add(name, "origin", view);
        }
        return Answer{status::ok, parts};
    });
}

Answer systemMetrics(const Services& services, Call&) {
    std::vector<std::string> names;
    for (const auto& node : services.fixedNodes) {
        names.push_back(node.name);
    }
    services.database.transact([&](pqxx::work& tx) {
        for (const auto& row : tx.exec("SELECT name FROM edge_nodes ORDER BY id")) {
            names.push_back(row[0].as<std::string>());
        }
    });
    json nodes = json::array();
    for (const auto& name : names) {
        const auto stored = services.redis.get("node:" + name);
        const auto live = stored ? json::parse(*stored) : json::object();
        const auto node = live.value("status", json::object());
        nodes.push_back(
            {{"name", name},
             {"cpu_percent", live.value("rates", json::object()).value("cpu_percent", json(nullptr))},
             {"memory_bytes", node.value("process", json::object()).value("memory_bytes", json(nullptr))},
             {"uptime_seconds", node.value("uptime_seconds", json(nullptr))},
             {"connections", node.value("connections", json(nullptr))}});
    }
    return {status::ok, nodes};
}

}  // namespace

void addLogRoutes(Router& router, const Services& services) {
    const auto see = Access::needs("logs.read");
    router.add(verb::get, "/api/logs/access", see,
               [services](Call& call) { return accessLog(services, call); });
    router.add(verb::get, "/api/logs/errors", see, eventLog(services, std::nullopt));
    router.add(verb::get, "/api/logs/origin", see, eventLog(services, "origin"));
    router.add(verb::get, "/api/logs/cache", see, eventLog(services, "cache"));
    router.add(verb::get, "/api/logs/edges", see, eventLog(services, "edge"));
}

void addSystemRoutes(Router& router, const Services& services) {
    router.add(verb::get, "/api/system/health", Access::open(), [services](Call&) {
        services.redis.ping();
        services.database.transact([](pqxx::work& tx) { tx.exec("SELECT 1"); });
        return Answer{status::ok, {{"status", "ok"}}};
    });
    router.add(verb::get, "/api/system/status", Access::needs("nodes.read"),
               [services](Call& call) { return systemStatus(services, call); });
    router.add(verb::get, "/api/system/metrics", Access::needs("metrics.read"),
               [services](Call& call) { return systemMetrics(services, call); });
}

}  // namespace cdn::api

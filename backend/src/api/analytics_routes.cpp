#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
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

struct Range {
    std::int64_t from = 0;  ///< Unix time.
    std::int64_t to = 0;
    int resolution = 10;  ///< Seconds per point.
};

/// The rows that exist for this period with a reasonable number of points: 10-second
/// rows are kept for a day and minutes for two weeks.
Range readRange(pqxx::work& tx, const Call& call) {
    constexpr std::int64_t hour = 3600;
    constexpr std::int64_t day = 24 * hour;
    Range range;
    std::int64_t now = 0;
    try {
        const auto row =
            tx.exec("SELECT floor(extract(epoch FROM coalesce($1::timestamptz, "
                    "coalesce($2::timestamptz, now()) - interval '1 hour')))::bigint, "
                    "floor(extract(epoch FROM coalesce($2::timestamptz, now())))::bigint, "
                    "floor(extract(epoch FROM now()))::bigint",
                    pqxx::params{readOptional(call, "from"), readOptional(call, "to")})
                .one_row();
        range.from = row[0].as<std::int64_t>();
        range.to = row[1].as<std::int64_t>();
        now = row[2].as<std::int64_t>();
    } catch (const pqxx::data_exception&) {
        throw invalidTime();
    }
    if (range.from >= range.to || range.to - range.from > 400 * day) {
        throw invalid({{"from", "must be before to, and at most 400 days"}});
    }
    const auto length = range.to - range.from;
    const auto age = now - range.from;
    range.resolution = length <= hour + 60 && age < 23 * hour       ? 10
                       : length <= day + 60 && age < 13 * day ? 60
                                                              : 3600;
    range.from = range.from / range.resolution * range.resolution;
    return range;
}

/// Everything that is known about one interval, summed over the chosen nodes.
struct Point {
    std::int64_t requests = 0;
    std::vector<std::int64_t> classes;
    double latencySum = 0;
    std::vector<std::int64_t> buckets;
    std::int64_t hits = 0;
    std::int64_t misses = 0;
    std::int64_t revalidated = 0;
    std::int64_t stale = 0;
    std::int64_t bypassed = 0;
    std::int64_t originRequests = 0;
    std::int64_t originFailures = 0;
    std::optional<double> cpu;
    std::optional<std::int64_t> memory;
    std::int64_t bytes = 0;

    void add(const Point& other) {
        const auto addList = [](std::vector<std::int64_t>& to, const std::vector<std::int64_t>& from) {
            to.resize(std::max(to.size(), from.size()));
            for (std::size_t i = 0; i < from.size(); ++i) {
                to[i] += from[i];
            }
        };
        requests += other.requests;
        addList(classes, other.classes);
        latencySum += other.latencySum;
        addList(buckets, other.buckets);
        hits += other.hits;
        misses += other.misses;
        revalidated += other.revalidated;
        stale += other.stale;
        bypassed += other.bypassed;
        originRequests += other.originRequests;
        originFailures += other.originFailures;
        bytes += other.bytes;
    }
    [[nodiscard]] std::int64_t ofClass(std::size_t number) const {
        return number <= classes.size() ? classes[number - 1] : 0;
    }
};

/// The points of one node, or of all nodes with a role. Intervals without a row are
/// missing: that there was no measurement is not the same as zero.
std::map<std::int64_t, Point> readPoints(pqxx::work& tx, const Range& range,
                                         const std::optional<std::string>& node,
                                         const std::string& role) {
    std::map<std::int64_t, Point> points;
    for (const auto& row : tx.exec(
             "SELECT extract(epoch FROM bucket_start)::bigint, sum(requests), "
             "sum_arrays(by_status_class), sum(latency_sum_s), sum_arrays(latency_buckets), "
             "sum(cache_hits), sum(cache_misses), sum(cache_revalidated), sum(cache_stale), "
             "sum(cache_bypassed), sum(origin_requests), sum(origin_failures), avg(cpu_percent), "
             "sum(memory_bytes), sum(sent_bytes) "
             "FROM traffic_metrics JOIN bandwidth_metrics "
             "USING (resolution_s, node_name, bucket_start) "
             "WHERE resolution_s = $1 AND bucket_start >= to_timestamp($2) "
             "AND bucket_start < to_timestamp($3) "
             "AND ($4::text IS NULL AND traffic_metrics.node_role = $5 OR node_name = $4) "
             "GROUP BY 1",
             pqxx::params{range.resolution, range.from, range.to, node, role})) {
        Point point;
        point.requests = row[1].as<std::int64_t>();
        point.classes = readArray(row[2].view());
        point.latencySum = row[3].as<double>();
        point.buckets = readArray(row[4].view());
        point.hits = row[5].as<std::int64_t>();
        point.misses = row[6].as<std::int64_t>();
        point.revalidated = row[7].as<std::int64_t>();
        point.stale = row[8].as<std::int64_t>();
        point.bypassed = row[9].as<std::int64_t>();
        point.originRequests = row[10].as<std::int64_t>();
        point.originFailures = row[11].as<std::int64_t>();
        point.cpu = row[12].as<std::optional<double>>();
        point.memory = row[13].as<std::optional<std::int64_t>>();
        point.bytes = row[14].as<std::int64_t>();
        points.emplace(row[0].as<std::int64_t>(), std::move(point));
    }
    return points;
}

struct Line {
    std::string name;
    std::string unit;
    std::function<json(const Point&)> value;
};

json seriesOf(const Range& range, const std::map<std::int64_t, Point>& points,
              const std::vector<Line>& lines) {
    Point total;
    for (const auto& [time, point] : points) {
        total.add(point);
    }
    json times = json::array();
    json described = json::array();
    for (const auto& line : lines) {
        // Neither can be summed up over time.
        const bool hasTotal = !points.empty() && line.name != "cpu" && line.name != "memory";
        described.push_back({{"name", line.name},
                             {"unit", line.unit},
                             {"total", hasTotal ? line.value(total) : json(nullptr)},
                             {"values", json::array()}});
    }
    // The last 10 seconds are still being counted and would look like a drop.
    const auto end = range.resolution == 10 ? range.to - 10 : range.to;
    for (auto time = range.from; time < end; time += range.resolution) {
        times.push_back(time);
        const auto it = points.find(time);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            described[i]["values"].push_back(it == points.end() ? json(nullptr)
                                                                : lines[i].value(it->second));
        }
    }
    return {{"resolution_seconds", range.resolution}, {"times", times}, {"lines", described}};
}

/// Unix times as the API promises them. PostgreSQL does it for all at once.
void formatTimes(pqxx::work& tx, json& series) {
    series["times"] = json::parse(
        tx.exec("SELECT coalesce(json_agg(to_timestamp(value::bigint) ORDER BY position), '[]') "
                "FROM json_array_elements_text($1::json) WITH ORDINALITY AS t(value, position)",
                pqxx::params{series["times"].dump()})
            .one_row()[0]
            .view());
}

const Line kSent{"sent", "bytes", [](const Point& p) { return json(p.bytes); }};
const Line kRequests{"requests", "requests", [](const Point& p) { return json(p.requests); }};

Line classLine(std::size_t number) {
    return {std::to_string(number) + "xx", "requests",
            [number](const Point& p) { return json(p.ofClass(number)); }};
}

Line percentileLine(const std::string& name, double q) {
    return {name, "ms", [q](const Point& p) { return percentileOf(p.buckets, q); }};
}

const std::vector<Line> kLatency{
    {"average", "ms",
     [](const Point& p) {
         return p.requests == 0 ? json(nullptr)
                                : json(p.latencySum * 1000 / static_cast<double>(p.requests));
     }},
    percentileLine("p50", 0.5), percentileLine("p95", 0.95), percentileLine("p99", 0.99)};

const std::vector<Line> kCache{
    {"hits", "requests", [](const Point& p) { return json(p.hits); }},
    {"misses", "requests", [](const Point& p) { return json(p.misses); }},
    {"revalidated", "requests", [](const Point& p) { return json(p.revalidated); }},
    {"stale", "requests", [](const Point& p) { return json(p.stale); }},
    {"bypassed", "requests", [](const Point& p) { return json(p.bypassed); }}};

/// A route that shows these lines for the node in the query, or else for all nodes with
/// this role. Totals of the CDN are those of the router: adding the edges would count
/// every request twice.
Router::Route series(const Services& services, std::vector<Line> lines, std::string role) {
    return [services, lines = std::move(lines), role = std::move(role)](Call& call) {
        return services.database.transact([&](pqxx::work& tx) {
            const auto range = readRange(tx, call);
            auto result =
                seriesOf(range, readPoints(tx, range, readOptional(call, "node"), role), lines);
            formatTimes(tx, result);
            return Answer{status::ok, std::move(result)};
        });
    };
}

Answer errors(const Services& services, Call& call) {
    return services.database.transact([&](pqxx::work& tx) {
        const auto range = readRange(tx, call);
        const auto node = readOptional(call, "node");
        auto result = seriesOf(range, readPoints(tx, range, node, "router"), {classLine(4), classLine(5)});
        const auto origin = seriesOf(range, readPoints(tx, range, node, "edge"),
                                     {{"origin_failures", "requests",
                                       [](const Point& p) { return json(p.originFailures); }}});
        result["lines"].push_back(origin["lines"][0]);
        formatTimes(tx, result);
        return Answer{status::ok, std::move(result)};
    });
}

Answer edgeMetrics(const Services& services, Call& call) {
    const auto id = call.id();
    return services.database.transact([&](pqxx::work& tx) {
        const auto rows = tx.exec("SELECT name FROM edge_nodes WHERE id = $1", pqxx::params{id});
        if (rows.empty()) {
            throw notFound("this edge");
        }
        const auto range = readRange(tx, call);
        auto lines = kLatency;
        lines.insert(lines.begin(),
                     {kRequests, kSent, kCache[0], kCache[1],
                      {"cpu", "percent", [](const Point& p) { return p.cpu ? json(*p.cpu) : json(nullptr); }},
                      {"memory", "bytes",
                       [](const Point& p) { return p.memory ? json(*p.memory) : json(nullptr); }}});
        auto result =
            seriesOf(range, readPoints(tx, range, rows[0][0].as<std::string>(), "edge"), lines);
        formatTimes(tx, result);
        return Answer{status::ok, std::move(result)};
    });
}

Answer distribution(const Services& services, Call& call) {
    return services.database.transact([&](pqxx::work& tx) {
        const auto range = readRange(tx, call);
        json edges = json::array();
        std::int64_t total = 0;
        // Edges that got nothing belong into the picture too.
        for (const auto& row : tx.exec(
                 "SELECT name, coalesce(sum(requests), 0), "
                 "coalesce((sum_arrays(by_status_class))[5], 0), coalesce(sum(sent_bytes), 0) "
                 "FROM edge_nodes LEFT JOIN (traffic_metrics JOIN bandwidth_metrics "
                 "USING (resolution_s, node_name, bucket_start)) ON node_name = name "
                 "AND resolution_s = $1 AND bucket_start >= to_timestamp($2) "
                 "AND bucket_start < to_timestamp($3) GROUP BY id, name ORDER BY id",
                 pqxx::params{range.resolution, range.from, range.to})) {
            total += row[1].as<std::int64_t>();
            edges.push_back({{"edge", row[0].as<std::string>()},
                             {"requests", row[1].as<std::int64_t>()},
                             {"failures", row[2].as<std::int64_t>()},
                             {"sent_bytes", row[3].as<std::int64_t>()}});
        }
        for (auto& edge : edges) {
            edge["share"] = total == 0 ? json(nullptr)
                                       : json(edge["requests"].get<double>() / static_cast<double>(total));
        }
        return Answer{status::ok, edges};
    });
}

Answer overview(const Services& services, Call& call) {
    return services.database.transact([&](pqxx::work& tx) {
        const auto range = readRange(tx, call);
        const auto sum = [&](const std::string& role) {
            Point total;
            for (const auto& [time, point] : readPoints(tx, range, std::nullopt, role)) {
                total.add(point);
            }
            return total;
        };
        const auto visitors = sum("router");
        const auto edgeSum = sum("edge");
        const auto hitRatio =
            hitRatioOf(edgeSum.hits, edgeSum.misses, edgeSum.revalidated, edgeSum.stale);
        const auto edges = viewEdges(services, tx);
        json origins = json::array();
        for (const auto& [name, view] : viewOrigins(tx, edges)) {
            origins.push_back({{"name", name}, {"state", view.state}});
        }
        json classes;
        for (std::size_t i = 1; i <= 5; ++i) {
            classes[std::to_string(i) + "xx"] = visitors.ofClass(i);
        }
        return Answer{
            status::ok,
            {{"requests", visitors.requests},
             {"sent_bytes", visitors.bytes},
             {"hit_ratio", hitRatio},
             {"miss_ratio", hitRatio.is_null() ? json(nullptr) : json(1 - hitRatio.get<double>())},
             {"error_ratio", visitors.requests == 0
                                 ? json(nullptr)
                                 : json(static_cast<double>(visitors.ofClass(5)) /
                                        static_cast<double>(visitors.requests))},
             {"latency_average_ms", kLatency[0].value(visitors)},
             // Degraded edges still answer visitors.
             {"edges_online", std::ranges::count_if(edges,
                                                    [](const auto& edge) {
                                                        return edge.second.state == "online" ||
                                                               edge.second.state == "degraded";
                                                    })},
             {"edges_total", edges.size()},
             {"origins", origins},
             {"by_status_class", classes}}};
    });
}

}  // namespace

void addAnalyticsRoutes(Router& router, const Services& services) {
    const auto with = [&](Answer (*route)(const Services&, Call&)) {
        return [services, route](Call& call) { return route(services, call); };
    };
    const auto see = Access::needs("metrics.read");
    const std::vector<Line> classes{classLine(1), classLine(2), classLine(3), classLine(4), classLine(5)};
    router.add(verb::get, "/api/dashboard/overview", see, with(overview));
    router.add(verb::get, "/api/dashboard/traffic", see, series(services, classes, "router"));
    router.add(verb::get, "/api/dashboard/bandwidth", see, series(services, {kSent}, "router"));
    router.add(verb::get, "/api/dashboard/cache", see, series(services, kCache, "edge"));
    router.add(verb::get, "/api/analytics/requests", see, series(services, classes, "router"));
    router.add(verb::get, "/api/analytics/bandwidth", see, series(services, {kSent}, "router"));
    router.add(verb::get, "/api/analytics/latency", see, series(services, kLatency, "router"));
    router.add(verb::get, "/api/analytics/errors", see, with(errors));
    router.add(verb::get, "/api/analytics/edge-distribution", see, with(distribution));
    router.add(verb::get, "/api/edges/{id}/metrics", see, with(edgeMetrics));
    router.add(verb::get, "/api/loadbalancer/stats", Access::needs("nodes.read"), with(distribution));
}

}  // namespace cdn::api

#include "control/collector.hpp"

#include <algorithm>
#include <charconv>
#include <future>
#include <utility>

#include <boost/asio/ip/address.hpp>

#include "common/config.hpp"

namespace cdn::control {
namespace {

using nlohmann::json;
using network::http::verb;

constexpr std::size_t kLogPage = 2000;
/// Per visit. More than a node keeps, so that one visit is enough to catch up.
constexpr int kMaxLogPages = 6;
constexpr std::chrono::seconds kStateLifetime{30};
constexpr std::chrono::minutes kMaintenanceInterval{1};

/// Counters since the last visit; everything if the node has been restarted since.
class Difference {
public:
    Difference(const json& now, const json* before) : now_(now), before_(before) {}

    std::int64_t number(const std::string& pointer) const {
        const json::json_pointer path(pointer);
        const auto value = now_.value(path, std::int64_t{0});
        const auto old = before_ ? before_->value(path, std::int64_t{0}) : 0;
        return std::max<std::int64_t>(value - old, 0);
    }
    double real(const std::string& pointer) const {
        const json::json_pointer path(pointer);
        const auto read = [&](const json& from) {
            return from.contains(path) && from.at(path).is_number() ? from.at(path).get<double>()
                                                                    : 0.0;
        };
        return std::max(read(now_) - (before_ ? read(*before_) : 0.0), 0.0);
    }
    std::vector<std::int64_t> list(const std::string& pointer) const {
        const json::json_pointer path(pointer);
        auto values = now_.at(path).get<std::vector<std::int64_t>>();
        if (before_) {
            const auto old = before_->at(path).get<std::vector<std::int64_t>>();
            for (std::size_t i = 0; i < std::min(values.size(), old.size()); ++i) {
                values[i] = std::max<std::int64_t>(values[i] - old[i], 0);
            }
        }
        return values;
    }

private:
    const json& now_;
    const json* before_;
};

/// In the form that PostgreSQL reads as an array.
std::string arrayText(const std::vector<std::int64_t>& values) {
    std::string text = "{";
    for (const auto value : values) {
        text += (text.size() > 1 ? "," : "") + std::to_string(value);
    }
    return text + "}";
}

/// False for a client address that PostgreSQL would refuse, such as fe80::1%eth0.
bool isPlainAddress(const json& client) {
    boost::system::error_code error;
    if (!client.is_string()) {
        return false;
    }
    const auto& text = client.get_ref<const std::string&>();
    static_cast<void>(boost::asio::ip::make_address(text, error));
    return !error && text.find('%') == std::string::npos;
}

}  // namespace

std::vector<FixedNode> parseNodes(const std::string& text, const std::string& role) {
    std::vector<FixedNode> nodes;
    std::string_view rest = text;
    while (!rest.empty()) {
        const auto item = rest.substr(0, rest.find(','));
        rest.remove_prefix(std::min(item.size() + 1, rest.size()));
        const auto equals = item.find('=');
        const auto colon = item.rfind(':');
        unsigned port = 0;
        if (equals != std::string_view::npos && colon != std::string_view::npos && colon > equals) {
            const auto digits = item.substr(colon + 1);
            const auto [end, error] =
                std::from_chars(digits.data(), digits.data() + digits.size(), port);
            if (error != std::errc{} || end != digits.data() + digits.size()) {
                port = 0;
            }
        }
        if (port < 1 || port > 65'535 || equals == 0 || colon == equals + 1) {
            throw common::ConfigError("expected name=host:port, got \"" + std::string{item} + "\"");
        }
        nodes.push_back({std::string{item.substr(0, equals)},
                         role,
                         {std::string{item.substr(equals + 1, colon - equals - 1)},
                          static_cast<std::uint16_t>(port)}});
    }
    return nodes;
}

void registerFirstNodes(database::Pool& database, const std::vector<FixedNode>& edges,
                        const std::vector<FixedNode>& origins) {
    database.transact([&](pqxx::work& tx) {
        const auto insert = [&](const std::string& table, const std::vector<FixedNode>& nodes) {
            tx.exec("LOCK TABLE " + table + " IN EXCLUSIVE MODE");  // Several servers may start.
            if (tx.exec("SELECT count(*) FROM " + table).one_row()[0].as<int>() > 0) {
                return;
            }
            for (const auto& node : nodes) {
                tx.exec("INSERT INTO " + table + " (name, host, port) VALUES ($1, $2, $3)",
                        pqxx::params{node.name, node.address.host, node.address.port});
            }
        };
        insert("edge_nodes", edges);
        insert("origin_servers", origins);
    });
}

Collector::Collector(database::Pool& database, database::Redis& redis, NodeClient& nodes,
                     std::vector<FixedNode> fixed, int keepLogDays, common::LoggerPtr logger)
    : database_(database),
      redis_(redis),
      nodes_(nodes),
      fixed_(std::move(fixed)),
      keepLogDays_(keepLogDays),
      logger_(std::move(logger)) {}

Collector::~Collector() { stop(); }

void Collector::start(std::chrono::milliseconds interval, std::function<void()> visited) {
    thread_ = std::jthread([this, interval, visited = std::move(visited)] {
        auto nextMaintenance = std::chrono::steady_clock::now();
        auto next = nextMaintenance;
        while (true) {
            try {
                // First of all: without partitions no log entry can be stored.
                if (std::chrono::steady_clock::now() >= nextMaintenance) {
                    maintain();
                    nextMaintenance = std::chrono::steady_clock::now() + kMaintenanceInterval;
                }
                collect(Clock::now());
                visited();
            } catch (const std::exception& error) {
                logger_->warn("collecting failed: {}", error.what());
            }
            // Not catching up on visits that took too long: one is as good as three.
            next = std::max(next + interval, std::chrono::steady_clock::now());
            std::unique_lock lock(mutex_);
            if (wake_.wait_until(lock, next, [this] { return stopping_; })) {
                return;
            }
        }
    });
}

void Collector::stop() {
    {
        const std::scoped_lock lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

std::vector<Collector::Node> Collector::listNodes() {
    std::vector<Node> nodes;
    for (const auto& node : fixed_) {
        nodes.push_back({node.name, node.role, node.address});
    }
    database_.transact([&](pqxx::work& tx) {
        for (const auto& row : tx.exec("SELECT name, host, port FROM edge_nodes ORDER BY id")) {
            nodes.push_back({row[0].as<std::string>(), "edge",
                             {row[1].as<std::string>(), row[2].as<std::uint16_t>()}});
        }
    });
    return nodes;
}

void Collector::collect(Clock::time_point now) {
    const auto nodes = listNodes();
    std::vector<std::future<NodeClient::Answer>> answers;
    for (const auto& node : nodes) {
        answers.push_back(nodes_.send(node.address, verb::get, "/cdn/status"));
    }
    std::vector<const Node*> reachable;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        const auto answer = answers[i].get();
        const auto status = json::parse(answer.body, nullptr, false);
        const bool valid = answer.status == 200 && status.is_object();
        try {
            noteState(node.name, valid,
                      valid ? "" : answer.status == 0 ? answer.body
                                                      : "status " + std::to_string(answer.status));
            if (valid) {
                storeStatus(node, status, now);
                reachable.push_back(&node);
            }
        } catch (const json::exception& error) {
            // Another version of the program, perhaps. The other nodes still count.
            logger_->warn("cannot read the status of {}: {}", node.name, error.what());
        }
    }

    // All at once again; most nodes need one page.
    for (int page = 0; page < kMaxLogPages && !reachable.empty(); ++page) {
        std::vector<std::future<NodeClient::Answer>> pages;
        for (const auto* node : reachable) {
            const auto& position = positions_[node->name];
            pages.push_back(nodes_.send(node->address, verb::get,
                                        "/cdn/logs?start=" + std::to_string(position.startId) +
                                            "&after=" + std::to_string(position.seq) +
                                            "&limit=" + std::to_string(kLogPage)));
        }
        std::vector<const Node*> unfinished;
        for (std::size_t i = 0; i < reachable.size(); ++i) {
            const auto answer = pages[i].get();
            const auto content = json::parse(answer.body, nullptr, false);
            if (answer.status != 200 || !content.is_object()) {
                continue;
            }
            try {
                storeLogs(*reachable[i], content);
                if (content.at("entries").size() == kLogPage) {
                    unfinished.push_back(reachable[i]);
                }
            } catch (const json::exception& error) {
                logger_->warn("cannot read the logs of {}: {}", reachable[i]->name, error.what());
            }
        }
        reachable = std::move(unfinished);
    }
}

void Collector::noteState(const std::string& node, bool online, const std::string& reason) {
    auto known = online_.find(node);
    if (known == online_.end()) {
        // After a start of the API server: what was noted last?
        const auto last = database_.transact([&](pqxx::work& tx) {
            const auto rows = tx.exec("SELECT kind FROM node_events WHERE node_name = $1 AND "
                                      "kind IN ('online', 'offline') ORDER BY id DESC LIMIT 1",
                                      pqxx::params{node});
            return rows.empty() ? std::string{} : rows[0][0].as<std::string>();
        });
        if (last.empty()) {
            known = online_.emplace(node, !online).first;  // Never seen: always news.
        } else {
            known = online_.emplace(node, last == "online").first;
        }
    }
    if (known->second == online) {
        return;
    }
    database_.transact([&](pqxx::work& tx) {
        tx.exec("INSERT INTO node_events (node_name, kind, detail) VALUES ($1, $2, $3)",
                pqxx::params{node, online ? "online" : "offline", reason});
    });
    known->second = online;
    logger_->info("node {} is {}{}{}", node, online ? "online" : "offline",
                  reason.empty() ? "" : ": ", reason);
}

void Collector::storeStatus(const Node& node, const json& status, Clock::time_point now) {
    const auto before = seen_.find(node.name);
    const bool first = before == seen_.end();
    // The clock can be set, or jump when a computer wakes up. That may distort the rates
    // of one visit, but never the counts.
    const double elapsed =
        first ? 0
              : std::max(std::chrono::duration<double>(now - before->second.at).count(), 1.0);
    const bool restarted =
        !first && status.at("start_id") != before->second.status.at("start_id");
    const Difference difference(status, first || restarted ? nullptr : &before->second.status);

    json state{{"at_ms", std::chrono::duration_cast<std::chrono::milliseconds>(
                             now.time_since_epoch()).count()},
               {"role", node.role},
               {"status", status}};
    if (!first) {
        const auto requests = difference.number("/requests");
        const auto bytes = difference.number("/sent_bytes");
        const auto classes = arrayText(difference.list("/responses"));
        const auto buckets = arrayText(difference.list("/latency/counts"));
        // On all processors together, so it can exceed 100.
        std::optional<double> cpu;
        if (status.at("process").at("cpu_seconds").is_number()) {
            cpu = difference.real("/process/cpu_seconds") / elapsed * 100;
        }
        std::optional<std::int64_t> memory;
        if (status.at("process").at("memory_bytes").is_number()) {
            memory = status["process"]["memory_bytes"].get<std::int64_t>();
        }
        state["rates"] = {
            {"requests_per_second", static_cast<double>(requests) / elapsed},
            {"sent_bytes_per_second", static_cast<double>(bytes) / elapsed},
            {"hits_per_second", static_cast<double>(difference.number("/cache/hit")) / elapsed},
            {"misses_per_second", static_cast<double>(difference.number("/cache/miss")) / elapsed},
            {"errors_per_second",
             static_cast<double>(difference.list("/responses").at(4)) / elapsed},
            {"cpu_percent", cpu ? json(*cpu) : json(nullptr)}};
        const auto bucket =
            std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count() / 10 * 10;
        database_.transact([&](pqxx::work& tx) {
            // Two visits usually fall into the same row.
            tx.exec("INSERT INTO traffic_metrics AS t VALUES (10, $1, to_timestamp($2), $3, $4, "
                    "$5::bigint[], $6, $7::bigint[], $8, $9, $10, $11, $12, $13, $14, $15, $16) "
                    "ON CONFLICT (resolution_s, node_name, bucket_start) DO UPDATE SET "
                    "requests = t.requests + excluded.requests, "
                    "by_status_class = add_arrays(t.by_status_class, excluded.by_status_class), "
                    "latency_sum_s = t.latency_sum_s + excluded.latency_sum_s, "
                    "latency_buckets = add_arrays(t.latency_buckets, excluded.latency_buckets), "
                    "cache_hits = t.cache_hits + excluded.cache_hits, "
                    "cache_misses = t.cache_misses + excluded.cache_misses, "
                    "cache_revalidated = t.cache_revalidated + excluded.cache_revalidated, "
                    "cache_stale = t.cache_stale + excluded.cache_stale, "
                    "cache_bypassed = t.cache_bypassed + excluded.cache_bypassed, "
                    "origin_requests = t.origin_requests + excluded.origin_requests, "
                    "origin_failures = t.origin_failures + excluded.origin_failures, "
                    "cpu_percent = coalesce((t.cpu_percent + excluded.cpu_percent) / 2, "
                    "                       excluded.cpu_percent), "
                    "memory_bytes = greatest(t.memory_bytes, excluded.memory_bytes)",
                    pqxx::params{node.name, bucket, node.role, requests, classes,
                                 difference.real("/latency/sum_seconds"), buckets,
                                 difference.number("/cache/hit"), difference.number("/cache/miss"),
                                 difference.number("/cache/revalidated"),
                                 difference.number("/cache/stale"),
                                 difference.number("/cache/bypass"),
                                 difference.number("/origin/requests"),
                                 difference.number("/origin/failures"), cpu, memory});
            tx.exec("INSERT INTO bandwidth_metrics AS t VALUES (10, $1, to_timestamp($2), $3, $4) "
                    "ON CONFLICT (resolution_s, node_name, bucket_start) DO UPDATE SET "
                    "sent_bytes = t.sent_bytes + excluded.sent_bytes",
                    pqxx::params{node.name, bucket, node.role, bytes});
            for (const auto& origin : status.value("origins", json::array())) {
                const auto countOf = [&](const char* field) {
                    std::int64_t old = 0;
                    if (!restarted) {
                        for (const auto& known : before->second.status.value("origins", json::array())) {
                            if (known.at("name") == origin.at("name")) {
                                old = known.at(field).get<std::int64_t>();
                            }
                        }
                    }
                    // Fewer than before: the origin was removed and added again.
                    const auto value = origin.at(field).get<std::int64_t>();
                    return value < old ? value : value - old;
                };
                const auto sent = countOf("requests");
                if (sent > 0) {
                    tx.exec("INSERT INTO origin_metrics AS t VALUES ($1, $2, to_timestamp($3), $4, "
                            "$5) ON CONFLICT (origin_name, edge_name, bucket_start) DO UPDATE SET "
                            "requests = t.requests + excluded.requests, "
                            "failures = t.failures + excluded.failures",
                            pqxx::params{origin.at("name").get<std::string>(), node.name,
                                         bucket / 60 * 60, sent, countOf("failures")});
                }
            }
        });
    }
    // Only now: if the database failed, the next visit covers this period as well.
    seen_.insert_or_assign(node.name, Seen{status, now});
    redis_.set("node:" + node.name, state.dump(), kStateLifetime);
}

void Collector::storeLogs(const Node& node, const json& page) {
    const auto startId = page.at("start_id").get<std::int64_t>();
    auto& position = positions_[node.name];
    const bool sameRun = position.startId == startId;
    json access = json::array();
    json events = json::array();
    std::uint64_t last = sameRun ? position.seq : 0;
    for (auto entry : page.at("entries")) {
        last = entry.at("seq").get<std::uint64_t>();
        if (entry.at("type") == "access") {
            if (!isPlainAddress(entry.at("client"))) {
                entry["client"] = nullptr;
            }
            access.push_back(std::move(entry));
        } else {
            events.push_back(std::move(entry));
        }
    }
    // After a start of the API server it is normal that old entries are gone.
    if (const auto lost = page.at("lost").get<std::int64_t>(); lost > 0 && sameRun) {
        logger_->warn("{} log entries of {} were lost", lost, node.name);
        events.push_back({{"at_ms", std::chrono::duration_cast<std::chrono::milliseconds>(
                                        Clock::now().time_since_epoch()).count()},
                          {"seq", -static_cast<std::int64_t>(position.seq) - 1},
                          {"level", "warning"},
                          {"category", "server"},
                          {"message", std::to_string(lost) + " log entries were lost: the node "
                                      "logs faster than they can be collected"}});
    }
    // Zero bytes cannot be stored in PostgreSQL; the JSON has them as \u0000.
    const auto textOf = [](const json& list) {
        auto text = list.dump(-1, ' ', false, json::error_handler_t::replace);
        for (auto at = text.find("\\u0000"); at != std::string::npos; at = text.find("\\u0000", at)) {
            text.replace(at, 6, "?");
        }
        return text;
    };
    database_.transact([&](pqxx::work& tx) {
        // An entry fetched twice is stored once. There are no partitions for what is
        // older than yesterday, or in the future because a clock is wrong.
        const std::string inRange =
            " WHERE to_timestamp(at_ms / 1000.0) >= (now() AT TIME ZONE 'UTC')::date - 1 "
            "AND to_timestamp(at_ms / 1000.0) < (now() AT TIME ZONE 'UTC')::date + 2 "
            "ON CONFLICT DO NOTHING";
        if (!access.empty()) {
            tx.exec("INSERT INTO access_logs (at, node_name, start_id, seq, node_role, client, "
                    "method, url, status, sent_bytes, duration_ms, cache_result) "
                    "SELECT to_timestamp(at_ms / 1000.0), $1, $2, seq, $3, client::inet, method, "
                    "url, status, sent_bytes, duration_ms, cache_result "
                    "FROM jsonb_to_recordset($4::jsonb) AS e(at_ms bigint, seq bigint, client text, "
                    "method text, url text, status smallint, sent_bytes bigint, duration_ms real, "
                    "cache_result text)" + inRange,
                    pqxx::params{node.name, startId, node.role, textOf(access)});
        }
        if (!events.empty()) {
            tx.exec("INSERT INTO error_logs (at, node_name, start_id, seq, level, category, message) "
                    "SELECT to_timestamp(at_ms / 1000.0), $1, $2, seq, level, category, message "
                    "FROM jsonb_to_recordset($3::jsonb) AS e(at_ms bigint, seq bigint, level text, "
                    "category text, message text)" + inRange,
                    pqxx::params{node.name, startId, textOf(events)});
        }
    });
    position = {startId, last};
}

void Collector::maintain() {
    database_.transact([&](pqxx::work& tx) {
        tx.exec("SELECT create_log_partitions(2, $1)", pqxx::params{keepLogDays_});
        // Computes the latest rows again, which costs little and needs no bookkeeping.
        const auto sumUp = [&](int from, int to, const char* since) {
            const auto window = " WHERE resolution_s = " + std::to_string(from) +
                                " AND bucket_start >= date_bin('" + std::to_string(to) +
                                " seconds', now() - interval '" + since + "', 'epoch') GROUP BY 2, 3, 4 ";
            const auto bucket = "date_bin('" + std::to_string(to) + " seconds', bucket_start, 'epoch')";
            const std::string key = "ON CONFLICT (resolution_s, node_name, bucket_start) DO UPDATE SET ";
            tx.exec("INSERT INTO traffic_metrics SELECT " + std::to_string(to) + ", node_name, " +
                    bucket + ", node_role, sum(requests), sum_arrays(by_status_class), "
                    "sum(latency_sum_s), sum_arrays(latency_buckets), sum(cache_hits), "
                    "sum(cache_misses), sum(cache_revalidated), sum(cache_stale), "
                    "sum(cache_bypassed), sum(origin_requests), sum(origin_failures), "
                    "avg(cpu_percent), max(memory_bytes) FROM traffic_metrics" + window + key +
                    "requests = excluded.requests, by_status_class = excluded.by_status_class, "
                    "latency_sum_s = excluded.latency_sum_s, "
                    "latency_buckets = excluded.latency_buckets, cache_hits = excluded.cache_hits, "
                    "cache_misses = excluded.cache_misses, "
                    "cache_revalidated = excluded.cache_revalidated, "
                    "cache_stale = excluded.cache_stale, cache_bypassed = excluded.cache_bypassed, "
                    "origin_requests = excluded.origin_requests, "
                    "origin_failures = excluded.origin_failures, "
                    "cpu_percent = excluded.cpu_percent, memory_bytes = excluded.memory_bytes");
            tx.exec("INSERT INTO bandwidth_metrics SELECT " + std::to_string(to) + ", node_name, " +
                    bucket + ", node_role, sum(sent_bytes) FROM bandwidth_metrics" + window + key +
                    "sent_bytes = excluded.sent_bytes");
        };
        sumUp(10, 60, "15 minutes");
        sumUp(60, 3600, "2 hours");
        for (const std::string table : {"traffic_metrics", "bandwidth_metrics"}) {
            tx.exec("DELETE FROM " + table + " WHERE "
                    "(resolution_s = 10 AND bucket_start < now() - interval '1 day') OR "
                    "(resolution_s = 60 AND bucket_start < now() - interval '14 days') OR "
                    "(resolution_s = 3600 AND bucket_start < now() - interval '1 year')");
        }
        tx.exec("DELETE FROM origin_metrics WHERE bucket_start < now() - interval '1 day'");
        tx.exec("DELETE FROM password_resets WHERE expires_at < now() - interval '1 day'");
    });
}

}  // namespace cdn::control

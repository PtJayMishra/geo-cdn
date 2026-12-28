#include "control/reconciler.hpp"

#include <future>
#include <optional>
#include <utility>

#include <nlohmann/json.hpp>

#include "control/desired_state.hpp"

namespace cdn::control {
namespace {

using network::http::verb;
using nlohmann::json;

constexpr int kPurgesPerRound = 200;
constexpr std::chrono::hours kProblemLifetime{24};

/// The "error" of a node's answer, or what else can be said about it.
std::string reasonIn(const NodeClient::Answer& answer) {
    if (answer.status == 0) {
        return answer.body;
    }
    const auto body = json::parse(answer.body, nullptr, false);
    return body.is_object() && body.contains("error") && body["error"].is_string()
               ? body["error"].get<std::string>()
               : "status " + std::to_string(answer.status);
}

}  // namespace

Reconciler::Reconciler(database::Pool& database, database::Redis& redis, NodeClient& nodes,
                       std::vector<FixedNode> routers, common::LoggerPtr logger)
    : database_(database),
      redis_(redis),
      nodes_(nodes),
      routers_(std::move(routers)),
      logger_(std::move(logger)) {}

Reconciler::~Reconciler() { stop(); }

void Reconciler::start(std::chrono::milliseconds interval) {
    thread_ = std::jthread([this, interval] {
        while (true) {
            try {
                reconcile();
            } catch (const std::exception& error) {
                logger_->warn("reconciling failed: {}", error.what());
            }
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, interval, [this] { return stopping_ || woken_; });
            if (stopping_) {
                return;
            }
            woken_ = false;
        }
    });
}

void Reconciler::wake() {
    {
        const std::scoped_lock lock(mutex_);
        woken_ = true;
    }
    wake_.notify_all();
}

void Reconciler::stop() {
    {
        const std::scoped_lock lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void Reconciler::reconcile() {
    std::int64_t wanted = 0;
    std::vector<Target> targets;
    const auto load = [&] {
        targets.clear();
        database_.transact([&](pqxx::work& tx) {
            const auto settings = loadSettings(tx);
            wanted = settings.version;
            const auto router = routerDocument(tx, settings);
            const auto edge = edgeDocument(tx, settings);
            for (const auto& node : routers_) {
                targets.push_back({node.name, node.address, router ? router->dump() : "", 0});
            }
            for (const auto& row : tx.exec("SELECT name, host, port, id FROM edge_nodes ORDER BY id")) {
                targets.push_back({row[0].as<std::string>(),
                                   {row[1].as<std::string>(), row[2].as<std::uint16_t>()},
                                   edge ? edge->dump() : "",
                                   row[3].as<std::int64_t>()});
            }
        });
    };
    load();

    std::vector<std::future<NodeClient::Answer>> answers;
    for (const auto& target : targets) {
        answers.push_back(nodes_.send(target.address, verb::get, "/cdn/status"));
    }
    std::vector<std::optional<std::int64_t>> reported;
    std::int64_t highest = 0;
    for (auto& pending : answers) {
        const auto answer = pending.get();
        const auto status = json::parse(answer.body, nullptr, false);
        reported.emplace_back();
        if (answer.status == 200 && status.is_object() && status.contains("config_version") &&
            status["config_version"].is_number_integer()) {
            reported.back() = status["config_version"].get<std::int64_t>();
            highest = std::max(highest, *reported.back());
        }
    }
    if (highest > wanted) {
        logger_->warn("nodes have settings of version {}, the database only {}: it seems to be "
                      "new. Its settings are sent to all nodes", highest, wanted);
        database_.transact([&](pqxx::work& tx) {
            lockSettings(tx);
            const auto settings = loadSettings(tx);
            skipVersions(tx, highest);
            saveSettings(tx, settings.settings, std::nullopt, "nodes knew a later version");
        });
        load();
    }

    for (std::size_t i = 0; i < std::min(targets.size(), reported.size()); ++i) {
        if (!reported[i]) {
            continue;  // Not reachable; it is asked again in the next round.
        }
        if (*reported[i] != wanted && !targets[i].document.empty()) {
            sendSettings(targets[i], *reported[i], wanted);
        }
        if (targets[i].edgeId != 0) {
            sendPurges(targets[i]);
        }
    }
}

void Reconciler::sendSettings(const Target& target, std::int64_t reported, std::int64_t wanted) {
    if (const auto it = refused_.find(target.name); it != refused_.end() && it->second == wanted) {
        return;
    }
    const auto answer =
        nodes_.send(target.address, verb::put, "/cdn/config", target.document).get();
    const auto note = [&](const char* kind, const std::string& detail) {
        database_.transact([&](pqxx::work& tx) {
            tx.exec("INSERT INTO node_events (node_name, kind, detail) VALUES ($1, $2, $3)",
                    pqxx::params{target.name, kind, detail});
        });
    };
    if (answer.status == 200) {
        logger_->info("node {} uses settings version {} (before: {})", target.name, wanted,
                      reported);
        refused_.erase(target.name);
        redis_.remove(problemKey(target.name));
        note("config_applied", "version " + std::to_string(wanted));
        return;
    }
    const auto reason = reasonIn(answer);
    logger_->warn("node {} does not take settings version {}: {}", target.name, wanted, reason);
    redis_.set(problemKey(target.name), reason, kProblemLifetime);
    if (answer.status == 422) {
        // The same settings will be refused again; wait for others.
        refused_[target.name] = wanted;
        note("config_rejected", "version " + std::to_string(wanted) + ": " + reason);
    }
}

void Reconciler::sendPurges(const Target& target) {
    struct Order {
        std::int64_t id;
        std::string body;
    };
    const auto orders = database_.transact([&](pqxx::work& tx) {
        std::vector<Order> open;
        for (const auto& row :
             tx.exec("SELECT o.id, o.kind, o.target FROM purge_deliveries d "
                     "JOIN purge_orders o ON o.id = d.order_id "
                     "WHERE d.edge_id = $1 AND d.delivered_at IS NULL ORDER BY o.id LIMIT $2",
                     pqxx::params{target.edgeId, kPurgesPerRound})) {
            const auto kind = row[1].as<std::string>();
            open.push_back({row[0].as<std::int64_t>(),
                            (kind == "all" ? json{{"all", true}}
                                           : json{{kind, row[2].as<std::string>()}}).dump()});
        }
        return open;
    });
    for (const auto& order : orders) {
        const auto answer =
            nodes_.send(target.address, verb::post, "/cache/purge", order.body).get();
        const bool done = answer.status == 200;
        database_.transact([&](pqxx::work& tx) {
            tx.exec("UPDATE purge_deliveries SET delivered_at = CASE WHEN $3 THEN now() END, "
                    "last_error = $4 WHERE order_id = $1 AND edge_id = $2",
                    pqxx::params{order.id, target.edgeId, done,
                                 done ? std::nullopt : std::optional(reasonIn(answer))});
        });
        if (!done) {
            return;  // In order, and there is no point in trying the others now.
        }
    }
}

}  // namespace cdn::control

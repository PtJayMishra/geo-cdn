#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "common/logger.hpp"
#include "control/node_client.hpp"
#include "database/pool.hpp"
#include "database/redis.hpp"

namespace cdn::control {

/// A node that belongs to the installation itself. Edges come from the database.
struct FixedNode {
    std::string name;
    std::string role;  ///< router or origin
    NodeAddress address;
};

/// "router=router:8080" and the like, separated by commas. Throws common::ConfigError.
[[nodiscard]] std::vector<FixedNode> parseNodes(const std::string& text, const std::string& role);

/// Registers these edges and origins if there are none yet, so that a new installation
/// shows the nodes it was started with.
void registerFirstNodes(database::Pool& database, const std::vector<FixedNode>& edges,
                        const std::vector<FixedNode>& origins);

/// Regularly fetches counters and log entries of all nodes and stores them. Nodes count
/// from their start; what is stored is the difference between two visits, so nothing is
/// counted while the API server is not running. Everything runs on one thread.
class Collector {
public:
    using Clock = std::chrono::system_clock;

    Collector(database::Pool& database, database::Redis& redis, NodeClient& nodes,
              std::vector<FixedNode> fixed, int keepLogDays, common::LoggerPtr logger);
    ~Collector();

    Collector(const Collector&) = delete;
    Collector& operator=(const Collector&) = delete;

    /// Works every `interval` until stop(), and calls `visited` after every visit.
    void start(std::chrono::milliseconds interval, std::function<void()> visited = [] {});
    void stop();

    /// One visit to all nodes; for tests, and used by start().
    void collect(Clock::time_point now);
    /// Adds 10-second rows up to minutes and hours, and deletes what is too old.
    void maintain();

private:
    struct Node {
        std::string name;
        std::string role;
        NodeAddress address;
    };
    struct Seen {
        nlohmann::json status;
        Clock::time_point at;
    };
    struct LogPosition {
        std::int64_t startId = 0;
        std::uint64_t seq = 0;
    };

    [[nodiscard]] std::vector<Node> listNodes();
    void storeStatus(const Node& node, const nlohmann::json& status, Clock::time_point now);
    void storeLogs(const Node& node, const nlohmann::json& page);
    /// Records in node_events if this is news.
    void noteState(const std::string& node, bool online, const std::string& reason);

    database::Pool& database_;
    database::Redis& redis_;
    NodeClient& nodes_;
    const std::vector<FixedNode> fixed_;
    const int keepLogDays_;
    const common::LoggerPtr logger_;

    std::map<std::string, Seen> seen_;
    std::map<std::string, LogPosition> positions_;
    std::map<std::string, bool> online_;

    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::jthread thread_;
};

}  // namespace cdn::control

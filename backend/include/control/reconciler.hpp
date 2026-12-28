#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/logger.hpp"
#include "control/collector.hpp"
#include "control/node_client.hpp"
#include "database/pool.hpp"
#include "database/redis.hpp"

namespace cdn::control {

/// Brings all nodes to the state that the database describes: sends the settings to
/// every node that does not have the latest version, and purges to every edge that has
/// not carried them out. A node that was away catches up by itself.
class Reconciler {
public:
    Reconciler(database::Pool& database, database::Redis& redis, NodeClient& nodes,
               std::vector<FixedNode> routers, common::LoggerPtr logger);
    ~Reconciler();

    Reconciler(const Reconciler&) = delete;
    Reconciler& operator=(const Reconciler&) = delete;

    /// Works every `interval`, and at once after wake(), until stop().
    void start(std::chrono::milliseconds interval);
    void wake();
    void stop();

    /// One round; for tests, and used by start().
    void reconcile();

    /// Redis key for the reason why a node does not accept the settings.
    [[nodiscard]] static std::string problemKey(const std::string& node) {
        return "config-problem:" + node;
    }

private:
    struct Target {
        std::string name;
        NodeAddress address;
        std::string document;  ///< Empty: there is nothing to send.
        std::int64_t edgeId = 0;  ///< Zero for a router.
    };

    void sendSettings(const Target& target, std::int64_t reported, std::int64_t wanted);
    void sendPurges(const Target& target);

    database::Pool& database_;
    database::Redis& redis_;
    NodeClient& nodes_;
    const std::vector<FixedNode> routers_;
    const common::LoggerPtr logger_;
    /// Versions that a node has refused, so that it is not asked again and again.
    std::map<std::string, std::int64_t> refused_;

    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    bool woken_ = false;
    std::jthread thread_;
};

}  // namespace cdn::control

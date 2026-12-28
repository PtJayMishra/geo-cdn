#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include "common/config.hpp"
#include "common/logger.hpp"
#include "network/upstream_client.hpp"

namespace cdn::edge {

/// One origin server as this edge sees it. Thread-safe.
struct Origin {
    using Clock = std::chrono::steady_clock;

    common::EdgeSettings::Origin config;
    std::shared_ptr<network::UpstreamClient> client;
    std::atomic<std::uint64_t> requests{0};
    std::atomic<std::uint64_t> failures{0};  ///< Requests that brought no response.
    /// After a failure it is left alone for a while, so that not every visitor has
    /// to find out again that it is down.
    std::atomic<Clock::time_point> avoidUntil{Clock::time_point::min()};

    [[nodiscard]] bool avoided() const { return Clock::now() < avoidUntil.load(); }
};

/// The settings of an edge, which can be replaced while it serves requests: whoever
/// took a snapshot keeps using it. Thread-safe.
class EdgeControl {
public:
    struct Snapshot {
        common::EdgeSettings settings;
        std::vector<std::shared_ptr<Origin>> origins;

        /// The rule for this request target, or null.
        [[nodiscard]] const common::CacheRule* ruleFor(std::string_view target) const;
    };

    EdgeControl(boost::asio::io_context& context, common::EdgeSettings settings,
                common::LoggerPtr logger);

    [[nodiscard]] std::shared_ptr<const Snapshot> snapshot() const;

    /// Origins whose settings stay the same keep their connections and counters.
    void apply(common::EdgeSettings settings);

    /// Sends the request to the first origin that works. Another one is tried if no
    /// connection could be made, and for GET and HEAD also if the exchange failed or
    /// the answer is 502, 503 or 504. Not after a timeout: the visitor has waited long
    /// enough, and the next request will use another origin. Throws like
    /// UpstreamClient::send() if none gave a response.
    [[nodiscard]] boost::asio::awaitable<network::UpstreamResponse> send(network::Request request);

private:
    boost::asio::io_context& context_;
    const common::LoggerPtr logger_;
    std::mutex applyMutex_;
    mutable std::mutex mutex_;
    std::shared_ptr<const Snapshot> current_;
};

}  // namespace cdn::edge

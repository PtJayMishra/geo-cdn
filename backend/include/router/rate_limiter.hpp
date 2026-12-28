#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>

#include <boost/asio/ip/address.hpp>

#include "cache/lru_cache.hpp"
#include "common/config.hpp"
#include "network/http_reply.hpp"

namespace cdn::router {

/// Token bucket per client address: `burst` requests at once, refilled at a
/// steady rate. Remembers a bounded number of clients. Thread-safe.
class RateLimiter {
public:
    using Clock = std::chrono::steady_clock;

    explicit RateLimiter(const common::RateLimitConfig& config);

    /// Changes the limits; clients keep what they have left.
    void configure(const common::RateLimitConfig& config);

    /// Counts a request and says whether it may proceed.
    [[nodiscard]] bool allow(const boost::asio::ip::address& client,
                             Clock::time_point now = Clock::now());

    [[nodiscard]] std::uint64_t rejected() const noexcept { return rejected_; }

private:
    struct Bucket {
        double tokens;
        Clock::time_point updated;
    };

    std::atomic<double> rate_{0};  ///< Changed under mutex_ only.
    std::mutex mutex_;
    double burst_ = 1;
    cache::LruCache<Bucket> buckets_;
    std::atomic<std::uint64_t> rejected_{0};
};

/// Answers 429 instead of calling `handler` for clients over their limit.
[[nodiscard]] network::Handler limitRate(std::shared_ptr<RateLimiter> limiter,
                                         network::Handler handler);

}  // namespace cdn::router

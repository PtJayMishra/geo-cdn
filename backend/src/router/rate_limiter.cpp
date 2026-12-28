#include "router/rate_limiter.hpp"

#include <algorithm>
#include <utility>

#include <boost/beast/http/empty_body.hpp>

#include "network/client_address.hpp"

namespace cdn::router {
namespace {

namespace http = network::http;

/// Each bucket counts as size 1, so this is a number of clients.
constexpr std::size_t kMaxClients = 100'000;

}  // namespace

RateLimiter::RateLimiter(const common::RateLimitConfig& config)
    : buckets_(kMaxClients) {
    configure(config);
}

void RateLimiter::configure(const common::RateLimitConfig& config) {
    const std::scoped_lock lock(mutex_);
    rate_ = config.requestsPerSecond;
    burst_ = std::max(config.burst, 1U);
}

bool RateLimiter::allow(const boost::asio::ip::address& client, Clock::time_point now) {
    if (rate_ <= 0) {
        return true;
    }
    const auto key = network::clientKey(client);
    const std::scoped_lock lock(mutex_);
    Bucket* bucket = buckets_.get(key);
    if (!bucket) {
        buckets_.put(key, {burst_, now}, 1);
        bucket = buckets_.get(key);
    }
    const std::chrono::duration<double> elapsed = now - bucket->updated;
    if (elapsed.count() > 0) {
        bucket->tokens = std::min(burst_, bucket->tokens + elapsed.count() * rate_);
        bucket->updated = now;
    }
    if (bucket->tokens < 1) {
        ++rejected_;
        return false;
    }
    bucket->tokens -= 1;
    return true;
}

network::Handler limitRate(std::shared_ptr<RateLimiter> limiter, network::Handler handler) {
    return [limiter = std::move(limiter), handler = std::move(handler)](
               const network::Request& request,
               const network::RequestContext& context) -> boost::asio::awaitable<network::Reply> {
        if (limiter->allow(context.remote.address())) {
            co_return co_await handler(request, context);
        }
        http::response<http::empty_body> response{http::status::too_many_requests,
                                                  request.version()};
        response.set(http::field::server, "cdn");
        response.set(http::field::retry_after, "1");
        response.content_length(0);
        response.keep_alive(request.keep_alive());
        co_return response;
    };
}

}  // namespace cdn::router

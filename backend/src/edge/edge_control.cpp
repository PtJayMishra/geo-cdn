#include "edge/edge_control.hpp"

#include <algorithm>
#include <exception>
#include <optional>
#include <utility>

#include <boost/beast/core/error.hpp>

#include "common/log_category.hpp"
#include "network/endpoint_dispatcher.hpp"

namespace cdn::edge {

namespace http = network::http;

namespace {

constexpr std::chrono::seconds kAvoidAfterFailure{5};

bool sameOrigin(const common::EdgeSettings::Origin& a, const common::EdgeSettings::Origin& b) {
    return a.name == b.name && a.upstream.host == b.upstream.host &&
           a.upstream.port == b.upstream.port &&
           a.upstream.connectTimeout == b.upstream.connectTimeout &&
           a.upstream.readTimeout == b.upstream.readTimeout;
}

bool isOutage(unsigned status) { return status >= 502 && status <= 504; }

}  // namespace

const common::CacheRule* EdgeControl::Snapshot::ruleFor(std::string_view target) const {
    const auto path = network::pathOf(target);
    const auto it = std::ranges::find_if(
        settings.rules, [&](const auto& rule) { return path.starts_with(rule.pathPrefix); });
    return it == settings.rules.end() ? nullptr : &*it;
}

EdgeControl::EdgeControl(boost::asio::io_context& context, common::EdgeSettings settings,
                         common::LoggerPtr logger)
    : context_(context), logger_(std::move(logger)) {
    apply(std::move(settings));
}

std::shared_ptr<const EdgeControl::Snapshot> EdgeControl::snapshot() const {
    const std::scoped_lock lock(mutex_);
    return current_;
}

void EdgeControl::apply(common::EdgeSettings settings) {
    const std::scoped_lock applying(applyMutex_);
    const auto old = snapshot();
    auto next = std::make_shared<Snapshot>();
    for (const auto& wanted : settings.origins) {
        std::shared_ptr<Origin> origin;
        if (old) {
            const auto it = std::ranges::find_if(old->origins, [&](const auto& known) {
                return sameOrigin(known->config, wanted);
            });
            origin = it == old->origins.end() ? nullptr : *it;
        }
        if (!origin) {
            origin = std::make_shared<Origin>();
            origin->config = wanted;
            origin->client = network::UpstreamClient::create(context_, wanted.upstream);
        }
        next->origins.push_back(std::move(origin));
    }
    next->settings = std::move(settings);
    const std::scoped_lock lock(mutex_);
    current_ = std::move(next);
}

boost::asio::awaitable<network::UpstreamResponse> EdgeControl::send(network::Request request) {
    const auto current = snapshot();
    auto candidates = current->origins;
    // Those that failed lately come last instead of being left out: if all did, trying
    // is still better than giving up.
    std::ranges::stable_partition(candidates, [](const auto& origin) { return !origin->avoided(); });
    const bool repeatable =
        request.method() == http::verb::get || request.method() == http::verb::head;

    std::optional<network::UpstreamResponse> outage;
    std::exception_ptr failure;
    for (const auto& origin : candidates) {
        bool mayRepeat = repeatable;
        ++origin->requests;
        try {
            auto response = co_await origin->client->send(request);
            if (!isOutage(response.head.result_int())) {
                origin->avoidUntil = Origin::Clock::time_point::min();
                co_return response;
            }
            // Passed on if no other origin does better.
            if (!outage) {
                outage.emplace(std::move(response));
            }
            failure = nullptr;
        } catch (const boost::system::system_error& error) {
            ++origin->failures;
            failure = std::current_exception();
            if (dynamic_cast<const network::ConnectError*>(&error)) {
                mayRepeat = true;  // Never sent.
            } else if (error.code() == boost::beast::error::timeout) {
                mayRepeat = false;
            }
            if (candidates.size() > 1) {
                logger_->log(common::kOriginLog, spdlog::level::warn, "origin {} failed: {}",
                             origin->config.name, error.what());
            }
        }
        origin->avoidUntil = Origin::Clock::now() + kAvoidAfterFailure;
        if (!mayRepeat) {
            break;
        }
    }
    if (outage) {
        co_return std::move(*outage);
    }
    std::rethrow_exception(failure);
}

}  // namespace cdn::edge

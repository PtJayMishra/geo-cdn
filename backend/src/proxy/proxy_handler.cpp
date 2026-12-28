#include "proxy/proxy_handler.hpp"

#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <boost/beast/core/error.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <boost/system/system_error.hpp>

#include "common/log_category.hpp"
#include "network/forwarding.hpp"
#include "network/upstream_client.hpp"
#include "router/load_balancer.hpp"

namespace cdn::proxy {
namespace {

namespace asio = boost::asio;
namespace http = network::http;
using network::Reply;
using network::Request;
using network::RequestContext;
using router::Edge;
using router::EdgeLease;

/// Keeps a request counted on its edge until the whole body has been sent.
class LeasedBody final : public network::BodySource {
public:
    LeasedBody(std::unique_ptr<network::BodySource> body, EdgeLease lease)
        : body_(std::move(body)), lease_(std::move(lease)) {}

    asio::awaitable<std::span<const char>> read() override { return body_->read(); }

private:
    std::unique_ptr<network::BodySource> body_;
    EdgeLease lease_;
};

common::UpstreamConfig upstreamSettings(const common::ProxyConfig& config) {
    common::UpstreamConfig upstream;
    upstream.connectTimeout = config.connectTimeout;
    upstream.readTimeout = config.readTimeout;
    upstream.idleTimeout = config.idleTimeout;
    upstream.maxIdleConnections = config.maxIdleConnections;
    return upstream;
}

class ProxyHandler {
public:
    ProxyHandler(const std::string& name, asio::io_context& context,
                 std::shared_ptr<const router::EdgePool> pool, const common::ProxyConfig& config,
                 common::LoggerPtr logger)
        : via_("1.1 " + name),
          pool_(std::move(pool)),
          balancer_(pool_),
          connections_(context, upstreamSettings(config)),
          logger_(std::move(logger)) {}

    asio::awaitable<Reply> handle(const Request& request, const RequestContext& context) {
        // Both would mean something other than passing on a request.
        if (request.method() == http::verb::connect || request.method() == http::verb::trace) {
            co_return network::makeErrorReply(request, http::status::not_implemented,
                                              "method not supported");
        }
        if (!request.target().starts_with('/')) {
            co_return network::makeErrorReply(request, http::status::bad_request, "invalid path");
        }

        const Request forwarded = network::makeForwardedRequest(request, context, via_);
        std::vector<const Edge*> tried;
        while (EdgeLease lease = balancer_.pick(tried)) {
            Attempt attempt = co_await tryEdge(lease.edge(), forwarded);
            if (attempt.response) {
                auto& response = *attempt.response;
                // In a variable: a loop over a temporary would not keep it alive.
                const auto settings = pool_->snapshot();
                for (const auto& [name, value] : settings->delivery.responseHeaders) {
                    response.head.set(name, value);
                }
                if (response.body) {
                    response.body =
                        std::make_unique<LeasedBody>(std::move(response.body), std::move(lease));
                }
                co_return network::makeRelayedReply(request, std::move(response), via_);
            }
            if (attempt.timedOut) {
                // Another edge would keep the client waiting just as long again.
                co_return network::makeErrorReply(request, http::status::gateway_timeout,
                                                  "edge timed out");
            }
            if (!attempt.mayRepeat) {
                co_return badGateway(request);
            }
            tried.push_back(&*lease);
        }
        co_return tried.empty() ? unavailable(request) : badGateway(request);
    }

private:
    struct Attempt {
        std::optional<network::UpstreamResponse> response;  ///< Empty if the edge failed.
        bool timedOut = false;   ///< Accepted the request but did not answer in time.
        bool mayRepeat = false;  ///< Trying another edge cannot do anything twice.
    };

    asio::awaitable<Attempt> tryEdge(std::shared_ptr<Edge> chosen, const Request& request) {
        Edge& edge = *chosen;
        Attempt attempt;
        ++edge.requests;
        try {
            attempt.response = co_await connections_.to(chosen)->send(request);
        } catch (const network::ConnectError& error) {
            // Never sent, so any method may go elsewhere.
            attempt.mayRepeat = true;
            logger_->log(common::kEdgeLog, spdlog::level::warn, "edge {} is unreachable: {}",
                         edge.config().name, error.what());
            // Counting this too takes a dead edge out sooner than probes alone.
            if (edge.recordProbe(false)) {
                logger_->log(common::kEdgeLog, spdlog::level::warn, "edge {} is unhealthy",
                             edge.config().name);
            }
        } catch (const boost::system::system_error& error) {
            attempt.timedOut = error.code() == boost::beast::error::timeout;
            attempt.mayRepeat =
                request.method() == http::verb::get || request.method() == http::verb::head;
            logger_->log(common::kEdgeLog, spdlog::level::warn, "edge {} failed for {}: {}",
                         edge.config().name, std::string_view{request.target()}, error.what());
        }
        if (!attempt.response) {
            ++edge.failures;
        }
        co_return attempt;
    }

    static Reply badGateway(const Request& request) {
        return network::makeErrorReply(request, http::status::bad_gateway, "edge unavailable");
    }

    static Reply unavailable(const Request& request) {
        http::response<http::empty_body> response{http::status::service_unavailable,
                                                  request.version()};
        response.set(http::field::server, "cdn");
        response.set(http::field::retry_after, "5");
        response.content_length(0);
        response.keep_alive(request.keep_alive());
        return response;
    }

    std::string via_;
    std::shared_ptr<const router::EdgePool> pool_;
    router::LoadBalancer balancer_;
    router::EdgeConnections connections_;
    common::LoggerPtr logger_;
};

}  // namespace

network::Handler makeProxyHandler(const std::string& name, asio::io_context& context,
                                  std::shared_ptr<const router::EdgePool> pool,
                                  const common::ProxyConfig& config, common::LoggerPtr logger) {
    const auto handler = std::make_shared<ProxyHandler>(name, context, std::move(pool), config,
                                                        std::move(logger));
    return [handler](const Request& request, const RequestContext& requestContext) {
        return handler->handle(request, requestContext);
    };
}

}  // namespace cdn::proxy

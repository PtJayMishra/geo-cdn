#include "router/delivery.hpp"

#include <algorithm>
#include <string>
#include <utility>

#include <boost/beast/http/empty_body.hpp>

namespace cdn::router {
namespace {

namespace http = network::http;
using network::Reply;
using network::Request;

/// The Host header without the port, in lower case.
std::string hostOf(const Request& request) {
    std::string host{std::string_view{request[http::field::host]}};
    // The colons of an IPv6 address are inside brackets.
    const auto colon = host.rfind(':');
    if (colon != std::string::npos && host.find(']', colon) == std::string::npos) {
        host.resize(colon);
    }
    std::ranges::transform(host, host.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return host;
}

Reply emptyReply(const Request& request, http::status status, http::field field,
                 const std::string& value) {
    http::response<http::empty_body> response{status, request.version()};
    response.set(http::field::server, "cdn");
    response.set(field, value);
    response.content_length(0);
    response.keep_alive(request.keep_alive());
    return response;
}

}  // namespace

network::Handler applyDeliveryRules(std::shared_ptr<const EdgePool> pool,
                                    std::optional<std::uint16_t> tlsPort,
                                    network::Handler handler) {
    return [pool = std::move(pool), tlsPort, handler = std::move(handler)](
               const Request& request,
               const network::RequestContext& context) -> boost::asio::awaitable<Reply> {
        const auto settings = pool->snapshot();
        const auto& rules = settings->delivery;
        const auto host = hostOf(request);
        if (!rules.domains.empty() && std::ranges::find(rules.domains, host) == rules.domains.end()) {
            co_return network::makeErrorReply(request, http::status::misdirected_request,
                                              "this host is not served here");
        }
        // Only for a path: anything else in the target could lead elsewhere.
        if (rules.redirectToHttps && tlsPort && !context.secure && !host.empty() &&
            request.target().starts_with('/')) {
            const auto port = *tlsPort == 443 ? "" : ":" + std::to_string(*tlsPort);
            co_return emptyReply(request, http::status::permanent_redirect, http::field::location,
                                 "https://" + host + port + std::string{request.target()});
        }
        const std::string_view method = request.method_string();
        if (!rules.allowedMethods.empty() &&
            std::ranges::find(rules.allowedMethods, method) == rules.allowedMethods.end()) {
            std::string allowed;
            for (const auto& name : rules.allowedMethods) {
                allowed += (allowed.empty() ? "" : ", ") + name;
            }
            co_return emptyReply(request, http::status::method_not_allowed, http::field::allow,
                                 allowed);
        }
        co_return co_await handler(request, context);
    };
}

}  // namespace cdn::router

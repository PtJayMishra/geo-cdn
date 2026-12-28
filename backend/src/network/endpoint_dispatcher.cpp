#include "network/endpoint_dispatcher.hpp"

#include <nlohmann/json.hpp>

namespace cdn::network {
namespace {

std::string allowedMethods(const std::map<http::verb, Handler>& methods) {
    std::string allowed;
    const auto append = [&allowed](http::verb verb) {
        if (!allowed.empty()) {
            allowed += ", ";
        }
        allowed += std::string_view{http::to_string(verb)};
    };
    for (const auto& [verb, handler] : methods) {
        append(verb);
        if (verb == http::verb::get && !methods.contains(http::verb::head)) {
            append(http::verb::head);
        }
    }
    return allowed;
}

}  // namespace

std::string_view pathOf(std::string_view target) noexcept {
    return target.substr(0, target.find('?'));
}

EndpointDispatcher::EndpointDispatcher()
    : fallback_([](const Request& request, const RequestContext&) -> boost::asio::awaitable<Reply> {
          co_return makeErrorReply(request, http::status::not_found, "not found");
      }) {}

void EndpointDispatcher::add(http::verb method, std::string path, Handler handler) {
    endpoints_[std::move(path)].insert_or_assign(method, std::move(handler));
}

void EndpointDispatcher::setFallback(Handler handler) { fallback_ = std::move(handler); }

boost::asio::awaitable<Reply> EndpointDispatcher::dispatch(const Request& request,
                                                           const RequestContext& context) const {
    const auto path = pathOf(request.target());
    const auto endpoint = endpoints_.find(std::string{path});
    if (endpoint == endpoints_.end()) {
        if (!reserved_.empty() && path.starts_with(reserved_)) {
            co_return makeErrorReply(request, http::status::not_found, "not found");
        }
        co_return co_await fallback_(request, context);
    }

    const MethodTable& methods = endpoint->second;
    auto method = methods.find(request.method());
    if (method == methods.end() && request.method() == http::verb::head) {
        method = methods.find(http::verb::get);
    }
    if (method != methods.end()) {
        co_return co_await method->second(request, context);
    }

    const nlohmann::json body{{"error", "method not allowed"}};
    auto response = makeResponse(request, http::status::method_not_allowed, "application/json",
                                 body.dump());
    response.set(http::field::allow, allowedMethods(methods));
    co_return std::move(response);
}

}  // namespace cdn::network

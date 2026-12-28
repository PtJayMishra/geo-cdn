#include "api/router.hpp"

#include <algorithm>
#include <charconv>
#include <exception>
#include <string_view>
#include <utility>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/string.hpp>
#include <boost/beast/http/empty_body.hpp>

#include "network/endpoint_dispatcher.hpp"

namespace cdn::api {
namespace {

namespace http = network::http;
using network::Request;
using nlohmann::json;

std::vector<std::string> split(std::string_view path) {
    std::vector<std::string> segments;
    while (!path.empty()) {
        path.remove_prefix(1);  // The slash.
        const auto end = std::min(path.find('/'), path.size());
        segments.emplace_back(path.substr(0, end));
        path.remove_prefix(end);
    }
    return segments;
}

bool isName(const std::string& segment) {
    return segment.starts_with('{') && segment.ends_with('}');
}

std::optional<std::map<std::string, std::string>> match(const std::vector<std::string>& pattern,
                                                        const std::vector<std::string>& path) {
    if (pattern.size() != path.size()) {
        return std::nullopt;
    }
    std::map<std::string, std::string> values;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (isName(pattern[i])) {
            values.emplace(pattern[i].substr(1, pattern[i].size() - 2), path[i]);
        } else if (pattern[i] != path[i]) {
            return std::nullopt;
        }
    }
    return values;
}

std::string cookieOf(const Request& request, std::string_view name) {
    std::string_view rest = request[http::field::cookie];
    while (!rest.empty()) {
        auto pair = rest.substr(0, rest.find(';'));
        rest.remove_prefix(std::min(pair.size() + 1, rest.size()));
        pair.remove_prefix(std::min(pair.find_first_not_of(' '), pair.size()));
        if (pair.starts_with(name) && pair.substr(name.size()).starts_with('=')) {
            return std::string{pair.substr(name.size() + 1)};
        }
    }
    return "";
}

std::string clientOf(const Request& request, const network::RequestContext& context,
                     bool behindProxy) {
    if (behindProxy) {
        // The last entry is the one that our own proxy has added.
        const std::string_view chain = request["X-Forwarded-For"];
        const auto comma = chain.rfind(',');
        auto last = comma == std::string_view::npos ? chain : chain.substr(comma + 1);
        last.remove_prefix(std::min(last.find_first_not_of(' '), last.size()));
        boost::system::error_code error;
        const auto address = boost::asio::ip::make_address(last, error);
        if (!error) {
            return address.to_string();
        }
    }
    return context.remote.address().to_string();
}

json errorBody(const ApiError& error) {
    json body{{"code", error.code}, {"message", error.what()}};
    if (!error.fields.empty()) {
        body["fields"] = error.fields;
    }
    return {{"error", std::move(body)}};
}

template <class Response>
void addCommonFields(Response& response) {
    // Answers depend on who asks and must not stay in any cache.
    response.set(http::field::cache_control, "no-store");
    response.set("X-Content-Type-Options", "nosniff");
}

http::response<http::string_body> jsonResponse(const Request& request, http::status status,
                                               const json& body) {
    auto response =
        network::makeResponse(request, status, "application/json",
                              body.dump(-1, ' ', false, json::error_handler_t::replace));
    addCommonFields(response);
    return response;
}

}  // namespace

std::int64_t Call::id() const {
    const auto& text = path.at("id");
    std::int64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value < 1) {
        throw notFound("this entry");
    }
    return value;
}

void Router::add(http::verb method, const std::string& path, Access access, Route route) {
    entries_.push_back({method, split(path), std::move(access), std::move(route)});
}

std::map<std::string, std::string> Router::describe() const {
    std::map<std::string, std::string> routes;
    for (const auto& entry : entries_) {
        std::string path;
        for (const auto& segment : entry.segments) {
            path += "/" + segment;
        }
        routes.emplace(std::string{std::string_view{http::to_string(entry.method)}} + " " + path,
                       entry.access.permission);
    }
    return routes;
}

void Router::authorize(Call& call, const Access& access) const {
    const auto& request = call.request;
    const std::string_view authorization = request[http::field::authorization];
    constexpr std::string_view scheme = "Bearer ";
    const bool withKey = authorization.size() > scheme.size() &&
                         boost::beast::iequals(authorization.substr(0, scheme.size()), scheme);

    // Another website can make a browser send a request with our cookie, but not with a
    // header of its own. Programs with a key are not browsers.
    const bool changes = request.method() != http::verb::get && request.method() != http::verb::head;
    if (changes && !withKey && request.count("X-CDN-Request") == 0) {
        throw forbidden("the header X-CDN-Request is missing");
    }
    if (access.kind == Access::Kind::Public) {
        return;
    }
    if (withKey) {
        call.principal = accounts_.byApiKey(std::string{authorization.substr(scheme.size())});
    } else if (const auto token = cookieOf(request, kSessionCookie); !token.empty()) {
        call.principal = accounts_.bySession(token);
    }
    if (!call.principal) {
        throw unauthenticated();
    }
    if (access.kind == Access::Kind::SessionOnly && call.principal->apiKeyId) {
        throw forbidden("this is not possible with an API key");
    }
    if (access.kind == Access::Kind::Permission &&
        !call.principal->permissions.contains(access.permission)) {
        throw forbidden("this needs the permission " + access.permission);
    }
}

Answer Router::run(const Request& request, const network::RequestContext& context) const {
    const auto path = split(network::pathOf(request.target()));
    const auto method = request.method() == http::verb::head ? http::verb::get : request.method();
    bool pathExists = false;
    for (const auto& entry : entries_) {
        auto values = match(entry.segments, path);
        if (!values) {
            continue;
        }
        pathExists = true;
        if (entry.method != method) {
            continue;
        }
        Call call{request, network::Query(request.target()),
                  clientOf(request, context, options_.behindProxy), std::move(*values), {}};
        authorize(call, entry.access);
        return entry.route(call);
    }
    if (pathExists) {
        throw ApiError(http::status::method_not_allowed, "bad_request", "method not allowed");
    }
    throw notFound("this address");
}

network::Reply Router::answer(const Request& request,
                              const network::RequestContext& context) const {
    const auto reply = [&](http::status status, const json& body) {
        return jsonResponse(request, status, body);
    };
    try {
        const auto result = run(request, context);
        if (result.data.is_null() && !result.nextCursor) {
            http::response<http::empty_body> response{result.status, request.version()};
            response.set(http::field::server, "cdn");
            addCommonFields(response);
            if (result.cookie) {
                response.set(http::field::set_cookie, *result.cookie);
            }
            if (result.status != http::status::no_content) {
                response.content_length(0);
            }
            response.keep_alive(request.keep_alive());
            return response;
        }
        json body{{"data", result.data}};
        if (result.nextCursor) {
            body["next_cursor"] = *result.nextCursor ? json(**result.nextCursor) : json(nullptr);
        }
        auto response = reply(result.status, body);
        if (result.cookie) {
            response.set(http::field::set_cookie, *result.cookie);
        }
        if (request.method() == http::verb::head) {
            http::response<http::empty_body> head;
            head.base() = response.base();
            return head;
        }
        return response;
    } catch (const ApiError& error) {
        return reply(error.status, errorBody(error));
    } catch (const std::exception& error) {
        // Logged in full, but the client learns nothing about internals.
        logger_->error("{} {} failed: {}", std::string_view{request.method_string()},
                       network::pathOf(request.target()), error.what());
        return reply(http::status::internal_server_error,
                     errorBody({http::status::internal_server_error, "internal",
                                "something went wrong on the server"}));
    }
}

network::Reply Router::refuse(const Request& request, const ApiError& error) const {
    return jsonResponse(request, error.status, errorBody(error));
}

boost::asio::awaitable<std::optional<network::Reply>> Router::admit(
    const Request& request, const network::RequestContext& context,
    const std::string& permission) const {
    const auto work = [&]() -> boost::asio::awaitable<std::optional<network::Reply>> {
        try {
            Call call{request, network::Query(request.target()),
                      clientOf(request, context, options_.behindProxy), {}, {}};
            authorize(call, Access::needs(permission));
            co_return std::nullopt;
        } catch (const ApiError& error) {
            co_return refuse(request, error);
        } catch (const std::exception& error) {
            logger_->error("checking a session failed: {}", error.what());
        }
        co_return refuse(request, unavailable("the session cannot be checked"));
    };
    co_return co_await boost::asio::co_spawn(workers_.get_executor(), work(),
                                             boost::asio::use_awaitable);
}

boost::asio::awaitable<network::Reply> Router::handle(
    const Request& request, const network::RequestContext& context) const {
    // Optional, because the result of co_spawn needs a default value.
    const auto work = [&]() -> boost::asio::awaitable<std::optional<network::Reply>> {
        co_return answer(request, context);
    };
    auto reply = co_await boost::asio::co_spawn(workers_.get_executor(), work(),
                                                boost::asio::use_awaitable);
    co_return std::move(*reply);
}

}  // namespace cdn::api

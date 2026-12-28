#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <boost/asio/thread_pool.hpp>
#include <nlohmann/json.hpp>

#include "api/error.hpp"
#include "common/logger.hpp"
#include "network/http_reply.hpp"
#include "network/query.hpp"
#include "security/accounts.hpp"

namespace cdn::api {

/// A request on its way through a route.
struct Call {
    const network::Request& request;
    network::Query query;
    std::string client;                       ///< Address of the browser.
    std::map<std::string, std::string> path;  ///< Values of the {names} in the route.
    std::optional<security::Principal> principal;

    /// The number in place of {id}. Throws a 404 if it is not one.
    [[nodiscard]] std::int64_t id() const;
    /// Who is logged in. Only for routes that are not public.
    [[nodiscard]] const security::Principal& user() const { return principal.value(); }
};

struct Answer {
    network::http::status status = network::http::status::ok;
    nlohmann::json data = nullptr;  ///< Sent as {"data": ...}, unless the status is 204 or 202.
    /// For lists that go on: sent as "next_cursor". The outer optional says whether the
    /// answer is such a list at all.
    std::optional<std::optional<std::string>> nextCursor = std::nullopt;
    std::optional<std::string> cookie = std::nullopt;  ///< Value for Set-Cookie.
};

/// Who may use a route.
struct Access {
    enum class Kind { Public, LoggedIn, SessionOnly, Permission };
    Kind kind;
    std::string permission;

    static Access open() { return {Kind::Public, ""}; }
    static Access loggedIn() { return {Kind::LoggedIn, ""}; }
    /// Not with an API key: for changes to the account itself.
    static Access session() { return {Kind::SessionOnly, ""}; }
    static Access needs(std::string name) { return {Kind::Permission, std::move(name)}; }
};

/// Finds the route for a request, checks who sent it and turns results and errors
/// into JSON. Routes run on `workers`, because they wait for databases.
class Router {
public:
    using Route = std::function<Answer(Call&)>;

    struct Options {
        /// Take the client address from X-Forwarded-For, which a proxy in front sets.
        /// Without a proxy anyone could forge it.
        bool behindProxy = false;
    };

    Router(security::Accounts& accounts, boost::asio::thread_pool& workers,
           common::LoggerPtr logger, Options options)
        : accounts_(accounts), workers_(workers), logger_(std::move(logger)), options_(options) {}

    /// `path` may contain names in braces, such as /api/users/{id}.
    void add(network::http::verb method, const std::string& path, Access access, Route route);

    [[nodiscard]] boost::asio::awaitable<network::Reply> handle(
        const network::Request& request, const network::RequestContext& context) const;

    /// For connections that are not answered by a route: nothing if the session or key has
    /// this permission, otherwise the refusal.
    [[nodiscard]] boost::asio::awaitable<std::optional<network::Reply>> admit(
        const network::Request& request, const network::RequestContext& context,
        const std::string& permission) const;
    [[nodiscard]] network::Reply refuse(const network::Request& request,
                                        const ApiError& error) const;

    /// "GET /api/users/{id}" and the permission it needs, or "" for none; for tests.
    [[nodiscard]] std::map<std::string, std::string> describe() const;

private:
    struct Entry {
        network::http::verb method;
        std::vector<std::string> segments;
        Access access;
        Route route;
    };

    [[nodiscard]] network::Reply answer(const network::Request& request,
                                        const network::RequestContext& context) const;
    [[nodiscard]] Answer run(const network::Request& request,
                             const network::RequestContext& context) const;
    void authorize(Call& call, const Access& access) const;

    security::Accounts& accounts_;
    boost::asio::thread_pool& workers_;
    common::LoggerPtr logger_;
    Options options_;
    std::vector<Entry> entries_;
};

inline constexpr const char* kSessionCookie = "cdn_session";

}  // namespace cdn::api

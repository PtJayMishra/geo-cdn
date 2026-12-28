#include "monitoring/purge.hpp"

#include <optional>
#include <utility>

#include <nlohmann/json.hpp>

#include "monitoring/edge_clients.hpp"

namespace cdn::monitoring {
namespace {

namespace asio = boost::asio;
namespace http = network::http;
using network::Reply;
using network::Request;
using network::RequestContext;
using nlohmann::json;

struct PurgeOrder {
    bool all = false;
    std::string key;   ///< Of one URL, or "".
    std::string path;  ///< Beginning of the paths to remove, or "".
};

std::optional<PurgeOrder> parseOrder(const std::string& body) {
    const auto document = json::parse(body, nullptr, false);
    // Exactly one key, so that a typo can never purge more than intended.
    if (!document.is_object() || document.size() != 1) {
        return std::nullopt;
    }
    if (const auto all = document.find("all"); all != document.end() && *all == true) {
        return PurgeOrder{true, "", ""};
    }
    if (const auto path = document.find("path"); path != document.end()) {
        if (!path->is_string() || !path->get_ref<const std::string&>().starts_with('/')) {
            return std::nullopt;
        }
        return PurgeOrder{false, "", path->get<std::string>()};
    }
    const auto url = document.find("url");
    if (url == document.end() || !url->is_string()) {
        return std::nullopt;
    }
    auto key = cache::cacheKeyForUrl(url->get<std::string>());
    if (!key) {
        return std::nullopt;
    }
    return PurgeOrder{false, std::move(*key), ""};
}

Reply badRequest(const Request& request) {
    return network::makeErrorReply(
        request, http::status::bad_request,
        R"(expected {"url": "http://host/path"}, {"path": "/beginning"} or {"all": true})");
}

}  // namespace

network::Handler makePurgeHandler(std::shared_ptr<cache::CacheStore> store) {
    return [store = std::move(store)](const Request& request,
                                      const RequestContext&) -> asio::awaitable<Reply> {
        const auto order = parseOrder(request.body());
        if (!order) {
            co_return badRequest(request);
        }
        if (order->all) {
            store->purgeAll();
        } else if (!order->path.empty()) {
            store->purgePath(order->path);
        } else {
            store->purge(order->key);
        }
        co_return network::makeJsonReply(request, http::status::ok, {{"purged", true}});
    };
}

network::Handler makePurgeFanOutHandler(std::shared_ptr<const router::EdgePool> pool,
                                        asio::io_context& context,
                                        const std::string& token) {
    const auto clients = std::make_shared<EdgeClients>(context, token);
    return [pool = std::move(pool), clients](const Request& request,
                                               const RequestContext&) -> asio::awaitable<Reply> {
        if (!parseOrder(request.body())) {
            co_return badRequest(request);
        }
        bool complete = true;
        json results = json::array();
        const auto snapshot = pool->snapshot();
        for (const auto& edge : snapshot->edges) {
            const auto answer =
                co_await clients->send(edge, http::verb::post, "/cache/purge", request.body());
            const bool purged = answer.status == 200;
            complete = complete && purged;
            results.push_back({{"name", edge->config().name}, {"purged", purged}});
        }
        co_return network::makeJsonReply(
            request, complete ? http::status::ok : http::status::bad_gateway,
            {{"purged", complete}, {"edges", std::move(results)}});
    };
}

}  // namespace cdn::monitoring

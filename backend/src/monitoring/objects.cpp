#include "monitoring/objects.hpp"

#include <algorithm>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "network/query.hpp"

namespace cdn::monitoring {
namespace {

using nlohmann::json;

/// Brings what an administrator types into the form of cacheUrl().
std::string normalized(std::string prefix) {
    for (const std::string scheme : {"http://", "https://"}) {
        if (prefix.starts_with(scheme)) {
            prefix.erase(0, scheme.size());
        }
    }
    const auto hostEnd = prefix.begin() + static_cast<std::ptrdiff_t>(
                                              std::min(prefix.find('/'), prefix.size()));
    std::transform(prefix.begin(), hostEnd, prefix.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return prefix;
}

}  // namespace

network::Handler makeObjectsHandler(std::shared_ptr<cache::CacheStore> store) {
    return [store = std::move(store)](
               const network::Request& request,
               const network::RequestContext&) -> boost::asio::awaitable<network::Reply> {
        const network::Query query(request.target());
        const auto limit = query.number("limit", 100);
        if (!limit || *limit < 1 || *limit > 1000) {
            co_return network::makeErrorReply(request, network::http::status::bad_request,
                                              "limit must be a number from 1 to 1000");
        }
        // One more than asked for shows whether there are others.
        auto found = co_await store->list(normalized(query.text("prefix")), query.text("after"),
                                          static_cast<std::size_t>(*limit) + 1);
        const bool more = found.size() > *limit;
        if (more) {
            found.pop_back();
        }
        json objects = json::array();
        for (const auto& info : found) {
            objects.push_back({{"url", info.url},
                               {"status", info.status},
                               {"content_type", info.contentType},
                               {"size_bytes", info.bodyBytes},
                               {"stored_at", info.storedAt.time_since_epoch().count()},
                               {"expires_at", info.expiresAt.time_since_epoch().count()},
                               {"in_memory", info.inMemory}});
        }
        co_return network::makeJsonReply(request, network::http::status::ok,
                                         {{"objects", std::move(objects)}, {"more", more}});
    };
}

}  // namespace cdn::monitoring

#pragma once

#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "network/http_reply.hpp"

namespace cdn::network {

/// Maps exact paths to handlers. Unmatched paths go to the fallback, which
/// is where a node plugs in its content or proxy handling.
class EndpointDispatcher {
public:
    EndpointDispatcher();

    /// GET handlers also answer HEAD; reply helpers omit the body.
    void add(http::verb method, std::string path, Handler handler);
    void setFallback(Handler handler);
    /// Paths that begin like this never reach the fallback: without a handler of
    /// their own they are not found.
    void reserve(std::string prefix) { reserved_ = std::move(prefix); }

    [[nodiscard]] boost::asio::awaitable<Reply> dispatch(const Request& request,
                                                         const RequestContext& context) const;

private:
    using MethodTable = std::map<http::verb, Handler>;

    std::unordered_map<std::string, MethodTable> endpoints_;
    Handler fallback_;
    std::string reserved_;  ///< Empty: nothing.
};

/// The request target without its query string.
[[nodiscard]] std::string_view pathOf(std::string_view target) noexcept;

}  // namespace cdn::network

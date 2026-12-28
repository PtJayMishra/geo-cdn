#pragma once

#include <cstdint>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include <boost/asio/io_context.hpp>

#include "network/upstream_client.hpp"

namespace cdn::control {

struct NodeAddress {
    std::string host;
    std::uint16_t port = 0;
    auto operator<=>(const NodeAddress&) const = default;
};

/// Sends administrative requests, and with them the admin token, to nodes of this CDN.
/// Never use it with an address that is not one of our own nodes. Thread-safe.
class NodeClient {
public:
    struct Answer {
        unsigned status = 0;  ///< Zero if the node did not answer.
        std::string body;     ///< Or the reason why it did not.
    };

    /// `context` must be run by other threads than those that wait for the answers.
    NodeClient(boost::asio::io_context& context, const std::string& token)
        : context_(context), authorization_("Bearer " + token) {}

    [[nodiscard]] std::future<Answer> send(const NodeAddress& node, network::http::verb method,
                                           std::string path, std::string body = "");

private:
    [[nodiscard]] std::shared_ptr<network::UpstreamClient> clientFor(const NodeAddress& node);

    boost::asio::io_context& context_;
    const std::string authorization_;
    std::mutex mutex_;
    std::map<NodeAddress, std::shared_ptr<network::UpstreamClient>> clients_;
};

}  // namespace cdn::control

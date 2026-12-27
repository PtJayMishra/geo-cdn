#pragma once

#include <memory>
#include <string>
#include <unordered_map>

#include <boost/asio/io_context.hpp>

#include "network/upstream_client.hpp"
#include "router/edge.hpp"

namespace cdn::monitoring {

/// Sends admin requests from the router to its edges, with a short timeout.
class EdgeClients {
public:
    EdgeClients(const router::EdgeList& edges, boost::asio::io_context& context,
                const std::string& token);

    struct Answer {
        unsigned status = 0;  ///< Zero if the edge did not answer.
        std::string body;
    };
    [[nodiscard]] boost::asio::awaitable<Answer> send(const router::Edge& edge,
                                                      network::http::verb method, std::string path,
                                                      std::string body = "") const;

private:
    std::string authorization_;
    std::unordered_map<const router::Edge*, std::shared_ptr<network::UpstreamClient>> clients_;
};

}  // namespace cdn::monitoring

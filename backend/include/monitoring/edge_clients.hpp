#pragma once

#include <memory>
#include <string>

#include <boost/asio/io_context.hpp>

#include "network/http_reply.hpp"
#include "router/edge_pool.hpp"

namespace cdn::monitoring {

/// Sends admin requests from the router to its edges, with a short timeout.
class EdgeClients {
public:
    EdgeClients(boost::asio::io_context& context, const std::string& token);

    struct Answer {
        unsigned status = 0;  ///< Zero if the edge did not answer.
        std::string body;
    };
    [[nodiscard]] boost::asio::awaitable<Answer> send(std::shared_ptr<router::Edge> edge,
                                                      network::http::verb method, std::string path,
                                                      std::string body = "");

private:
    std::string authorization_;
    router::EdgeConnections connections_;
};

}  // namespace cdn::monitoring

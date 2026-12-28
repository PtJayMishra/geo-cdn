#pragma once

#include <string_view>

#include <boost/beast/http/fields.hpp>

#include "network/http_reply.hpp"
#include "network/upstream_client.hpp"

namespace cdn::network {

/// Copies the headers an intermediary must pass on. Leaves out those that
/// describe one connection only: Connection and everything it names,
/// Transfer-Encoding, Upgrade and the like.
void copyEndToEndFields(const boost::beast::http::fields& from, boost::beast::http::fields& to);

/// Appends to a comma-separated list header such as Via, creating it if absent.
void appendToList(boost::beast::http::fields& fields, boost::beast::http::field name,
                  std::string_view value);

/// The request to send upstream on behalf of a client. `via` is this node's
/// entry for the Via header.
[[nodiscard]] Request makeForwardedRequest(const Request& request, const RequestContext& context,
                                           std::string_view via);

/// Turns an upstream response into the reply to `request`, framing the body in a
/// way that the client's HTTP version understands.
[[nodiscard]] Reply makeRelayedReply(const Request& request, UpstreamResponse&& upstream,
                                     std::string_view via);

}  // namespace cdn::network

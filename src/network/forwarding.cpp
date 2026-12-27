#include "network/forwarding.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <utility>

#include <boost/beast/core/string.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <boost/beast/http/rfc7230.hpp>

namespace cdn::network {
namespace {

using boost::beast::iequals;

constexpr std::array kHopByHop{
    http::field::connection, http::field::keep_alive,        http::field::proxy_authenticate,
    http::field::te,         http::field::proxy_authorization, http::field::proxy_connection,
    http::field::trailer,    http::field::transfer_encoding, http::field::upgrade,
};

bool namedByConnection(const http::fields& fields, boost::beast::string_view name) {
    const auto [first, last] = fields.equal_range(http::field::connection);
    return std::any_of(first, last, [&](const auto& connection) {
        const http::token_list tokens(connection.value());
        return std::any_of(tokens.begin(), tokens.end(),
                           [&](const auto& token) { return iequals(token, name); });
    });
}

}  // namespace

void copyEndToEndFields(const http::fields& from, http::fields& to) {
    for (const auto& field : from) {
        if (std::ranges::find(kHopByHop, field.name()) == kHopByHop.end() &&
            !namedByConnection(from, field.name_string())) {
            to.insert(field.name(), field.name_string(), field.value());
        }
    }
}

void appendToList(http::fields& fields, http::field name, std::string_view value) {
    std::string list;
    const auto [first, last] = fields.equal_range(name);
    for (auto it = first; it != last; ++it) {
        list += std::string_view{it->value()};
        list += ", ";
    }
    list += value;
    fields.set(name, list);
}

Request makeForwardedRequest(const Request& request, const RequestContext& context,
                             std::string_view via) {
    Request forwarded;
    forwarded.version(11);
    forwarded.method_string(request.method_string());
    forwarded.target(request.target());
    copyEndToEndFields(request, forwarded);
    forwarded.erase(http::field::content_length);
    forwarded.erase(http::field::expect);  // The body has already arrived.
    if (forwarded.count(http::field::host) == 0) {
        forwarded.set(http::field::host, "");  // HTTP/1.0 client; 1.1 needs the header.
    }
    appendToList(forwarded, http::field::via, via);
    const auto client = context.remote.address().to_string();
    std::string chain{std::string_view{forwarded["X-Forwarded-For"]}};
    forwarded.set("X-Forwarded-For", chain.empty() ? client : chain + ", " + client);
    forwarded.body() = request.body();
    forwarded.prepare_payload();
    return forwarded;
}

Reply makeRelayedReply(const Request& request, UpstreamResponse&& upstream, std::string_view via) {
    const auto fillHead = [&](auto& response) {
        response.version(request.version());
        response.result(upstream.head.result_int());
        response.reason(upstream.head.reason());
        copyEndToEndFields(upstream.head, response);
        appendToList(response, http::field::via, via);
        response.keep_alive(request.keep_alive());
    };
    if (!upstream.body) {
        http::response<http::empty_body> response;
        fillHead(response);
        // Without a length a client would wait for a body that never comes.
        if (request.method() != http::verb::head && response.need_eof()) {
            response.content_length(0);
        }
        return response;
    }

    StreamedResponse response;
    fillHead(response.head);
    response.head.erase(http::field::content_length);
    if (upstream.contentLength) {
        response.head.content_length(*upstream.contentLength);
    } else if (request.version() >= 11) {
        response.head.chunked(true);
    } else {
        response.head.keep_alive(false);  // HTTP/1.0: the end is the close.
    }
    response.body = std::move(upstream.body);
    return response;
}

}  // namespace cdn::network

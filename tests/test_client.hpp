#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>

#include "network/http_reply.hpp"

namespace cdn::test {

namespace asio = boost::asio;
namespace http = boost::beast::http;
using Response = http::response<http::string_body>;
using Headers = std::initializer_list<std::pair<http::field, std::string_view>>;

/// Blocking client over a real socket, so tests see actual wire behaviour.
class Client {
public:
    explicit Client(std::uint16_t port) : socket_(io_) {
        socket_.connect({asio::ip::address_v4::loopback(), port});
    }

    Response send(http::verb method, std::string_view target, bool keepAlive = true,
                  Headers headers = {}) {
        network::Request request{method, target, 11};
        request.set(http::field::host, "test");
        for (const auto& [name, value] : headers) {
            request.set(name, value);
        }
        request.keep_alive(keepAlive);
        http::write(socket_, request);
        return receive(method == http::verb::head);
    }

    Response get(std::string_view target, Headers headers = {}) {
        return send(http::verb::get, target, true, headers);
    }

    void sendRaw(std::string_view bytes) { asio::write(socket_, asio::buffer(bytes)); }

    Response receive(bool head = false) {
        http::response_parser<http::string_body> parser;
        parser.body_limit(boost::none);
        parser.skip(head);
        http::read(socket_, buffer_, parser);
        return parser.release();
    }

    /// Blocks until the server closes the connection.
    boost::system::error_code waitForClose() {
        boost::system::error_code error;
        std::string rest;
        asio::read(socket_, asio::dynamic_buffer(rest), error);
        return error;
    }

    /// Reads at least `bytes` more raw bytes and returns them.
    std::string readAtLeast(std::size_t bytes) {
        std::string data;
        asio::read(socket_, asio::dynamic_buffer(data), asio::transfer_at_least(bytes));
        return data;
    }

    asio::ip::tcp::socket& socket() { return socket_; }

private:
    asio::io_context io_;
    asio::ip::tcp::socket socket_;
    boost::beast::flat_buffer buffer_;
};

}  // namespace cdn::test

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>

namespace cdn::test {

namespace asio = boost::asio;
using asio::ip::tcp;
using namespace std::chrono_literals;

/// Server scripted byte by byte, for behaviour a real server would not show.
/// Handles one connection at a time.
class ScriptedServer {
public:
    using Script = std::function<void(ScriptedServer&, tcp::socket&)>;

    explicit ScriptedServer(Script script)
        : acceptor_(io_, {asio::ip::address_v4::loopback(), 0}),
          port_(acceptor_.local_endpoint().port()),
          script_(std::move(script)),
          thread_([this] { run(); }) {}

    ~ScriptedServer() {
        stopping_ = true;
        boost::system::error_code ignored;
        tcp::socket(io_).connect({asio::ip::address_v4::loopback(), port_}, ignored);
    }

    /// The next request's headers, or "" once the peer hangs up or the test
    /// ends. Polls, because the peer keeps idle connections open.
    std::string readRequest(tcp::socket& socket) const {
        std::string data;
        boost::system::error_code error;
        socket.non_blocking(true);
        while (!data.ends_with("\r\n\r\n")) {
            char c = 0;
            if (socket.read_some(asio::buffer(&c, 1), error) == 1) {
                data += c;
            } else if (error != asio::error::would_block || stopping_) {
                return "";
            } else {
                std::this_thread::sleep_for(1ms);
            }
        }
        socket.non_blocking(false);
        return data;
    }

    static void send(tcp::socket& socket, std::string_view bytes) {
        boost::system::error_code ignored;
        asio::write(socket, asio::buffer(bytes), ignored);
    }

    [[nodiscard]] std::uint16_t port() const { return port_; }
    [[nodiscard]] int connections() const { return connections_; }

private:
    void run() {
        while (true) {
            tcp::socket socket = acceptor_.accept();
            if (stopping_) {
                return;
            }
            ++connections_;
            script_(*this, socket);
        }
    }

    asio::io_context io_;
    tcp::acceptor acceptor_;
    std::uint16_t port_;
    Script script_;
    std::atomic<bool> stopping_{false};
    std::atomic<int> connections_{0};
    std::jthread thread_;
};

/// Answers every request on a connection with the same bytes.
inline ScriptedServer::Script always(std::string response) {
    return [response = std::move(response)](ScriptedServer& self, tcp::socket& socket) {
        while (!self.readRequest(socket).empty()) {
            ScriptedServer::send(socket, response);
        }
    };
}

/// Answers one request, then closes the connection.
inline ScriptedServer::Script once(std::string response) {
    return [response = std::move(response)](ScriptedServer& self, tcp::socket& socket) {
        self.readRequest(socket);
        ScriptedServer::send(socket, response);
        boost::system::error_code ignored;
        socket.shutdown(tcp::socket::shutdown_send, ignored);
    };
}

}  // namespace cdn::test

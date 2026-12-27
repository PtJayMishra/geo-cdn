// Measures how fast the CDN answers, using real nodes on this computer.
//
// Each simulated visitor sends its next request as soon as the last answer has
// arrived. The visitors run on the same computer as the nodes and compete with
// them for the processor, so the figures are lower than with separate machines.
// Compare them with each other and with earlier runs, not with other products.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <spdlog/fmt/fmt.h>

#include "cluster.hpp"
#include "test_client.hpp"

namespace {

using namespace cdn::test;
using Clock = std::chrono::steady_clock;
using asio::ip::tcp;

/// Otherwise every visitor would block one of the computer's few thousand ports
/// for some minutes, and running the test repeatedly would fail.
const asio::socket_base::linger kCloseAtOnce(true, 0);

struct Scenario {
    std::string name;
    std::string node;
    std::string path;
    int visitors;
    bool https = false;
    bool distinct = false;  ///< Every request asks for another URL.
};

struct Result {
    std::vector<float> milliseconds;  ///< One value per answered request.
    std::uint64_t bytes = 0;
    std::uint64_t errors = 0;
};

/// Requests `scenario.path` over one connection until the deadline.
template <class Stream>
void visit(Stream& stream, const Scenario& scenario, Clock::time_point deadline, Result& result) {
    static std::atomic<std::uint64_t> counter{0};
    boost::beast::flat_buffer buffer;
    buffer.reserve(64 * 1024);
    std::vector<char> body(64 * 1024);
    while (Clock::now() < deadline) {
        std::string request = "GET " + scenario.path;
        if (scenario.distinct) {
            request += "?" + std::to_string(++counter);
        }
        request += " HTTP/1.1\r\nHost: load\r\n\r\n";
        const auto started = Clock::now();
        asio::write(stream, asio::buffer(request));

        http::response_parser<http::empty_body> parser;
        http::read_header(stream, buffer, parser);
        const std::uint64_t length = parser.content_length().value_or(0);
        const auto buffered = std::min<std::uint64_t>(length, buffer.size());
        buffer.consume(static_cast<std::size_t>(buffered));
        for (auto rest = length - buffered; rest > 0;) {
            const auto wanted = static_cast<std::size_t>(std::min<std::uint64_t>(rest, body.size()));
            rest -= stream.read_some(asio::buffer(body.data(), wanted));
        }
        const std::chrono::duration<float, std::milli> elapsed = Clock::now() - started;
        if (parser.get().result() != http::status::ok) {
            ++result.errors;
            continue;
        }
        result.milliseconds.push_back(elapsed.count());
        result.bytes += length;
    }
}

void runVisitor(const Cluster& cluster, const Scenario& scenario, std::latch& ready,
                const std::atomic<Clock::time_point>& deadline, Result& result) {
    bool counted = false;
    const auto waitForOthers = [&] {
        counted = true;
        ready.arrive_and_wait();
    };
    try {
        asio::io_context io;
        const auto port = scenario.https ? cluster.httpsPort() : cluster.port(scenario.node);
        const tcp::endpoint endpoint(asio::ip::address_v4::loopback(), port);
        if (scenario.https) {
            asio::ssl::context tls(asio::ssl::context::tls_client);
            asio::ssl::stream<tcp::socket> stream(io, tls);
            stream.next_layer().connect(endpoint);
            stream.next_layer().set_option(tcp::no_delay(true));
            stream.next_layer().set_option(kCloseAtOnce);
            stream.handshake(asio::ssl::stream_base::client);
            waitForOthers();
            visit(stream, scenario, deadline, result);
        } else {
            tcp::socket socket(io);
            socket.connect(endpoint);
            socket.set_option(tcp::no_delay(true));
            socket.set_option(kCloseAtOnce);
            waitForOthers();
            visit(socket, scenario, deadline, result);
        }
    } catch (const std::exception&) {
        ++result.errors;
        if (!counted) {
            ready.count_down();
        }
    }
}

/// Runs one scenario, prints its row and returns the number of errors.
std::uint64_t measure(const Cluster& cluster, const Scenario& scenario,
                      std::chrono::duration<double> duration) {
    if (!scenario.distinct) {
        for (int i = 0; i < 4; ++i) {  // Fills the caches of both edges.
            Client(cluster.port(scenario.node)).get(scenario.path, {{http::field::host, "load"}});
        }
    }
    std::vector<Result> results(static_cast<std::size_t>(scenario.visitors));
    std::latch ready(scenario.visitors + 1);
    std::atomic<Clock::time_point> deadline{Clock::time_point::max()};
    Clock::time_point started;
    {
        std::vector<std::jthread> visitors;
        for (auto& result : results) {
            visitors.emplace_back([&] { runVisitor(cluster, scenario, ready, deadline, result); });
        }
        // Set before the last arrival, so every visitor sees it.
        started = Clock::now();
        deadline = started + std::chrono::duration_cast<Clock::duration>(duration);
        ready.arrive_and_wait();
    }
    const double seconds = std::chrono::duration<double>(Clock::now() - started).count();

    Result total;
    for (const auto& result : results) {
        total.milliseconds.insert(total.milliseconds.end(), result.milliseconds.begin(),
                                  result.milliseconds.end());
        total.bytes += result.bytes;
        total.errors += result.errors;
    }
    std::ranges::sort(total.milliseconds);
    const auto quantile = [&](double q) {
        const auto& all = total.milliseconds;
        return all.empty() ? 0.0F : all[static_cast<std::size_t>(q * (all.size() - 1))];
    };
    std::cout << fmt::format("{:<44}{:>9}{:>11.0f}{:>8.0f}{:>10.2f}{:>9.2f}{:>9.2f}{:>8}\n",
                             scenario.name, scenario.visitors,
                             static_cast<double>(total.milliseconds.size()) / seconds,
                             static_cast<double>(total.bytes) / 1e6 / seconds, quantile(0.5),
                             quantile(0.95), quantile(0.99), total.errors)
              << std::flush;
    return total.errors;
}

int run(std::chrono::duration<double> duration) {
    Cluster cluster;
    cluster.publish("page.html", std::string(1024, 'x'));
    cluster.publish("photo.jpg", std::string(100 * 1024, 'x'));
    cluster.publish("large.bin", std::string(4 * 1024 * 1024, 'x'));
    cluster.startAll();

    const std::array scenarios{
        Scenario{"origin directly, 1 KB", "origin", "/page.html", 64},
        Scenario{"edge directly, 1 KB, cached", "edge1", "/page.html", 64},
        Scenario{"router, 1 KB, cached", "router", "/page.html", 64},
        Scenario{"router, 1 KB, cached, single visitor", "router", "/page.html", 1},
        Scenario{"router, 1 KB, cached, HTTPS", "router", "/page.html", 64, true},
        Scenario{"router, 100 KB, cached", "router", "/photo.jpg", 64},
        Scenario{"router, 4 MB, cached", "router", "/large.bin", 16},
        Scenario{"router, 1 KB, never cached before", "router", "/page.html", 64, false, true},
    };
    std::cout << fmt::format("{:<44}{:>9}{:>11}{:>8}{:>10}{:>9}{:>9}{:>8}\n", "", "visitors",
                             "requests/s", "MB/s", "median ms", "p95 ms", "p99 ms", "errors");
    std::uint64_t errors = 0;
    for (const auto& scenario : scenarios) {
        errors += measure(cluster, scenario, duration);
    }

    std::cout << "\nMost memory used, and time to stop afterwards:\n";
    for (const auto* node : {"origin", "edge1", "edge2", "router"}) {
        auto& process = cluster.process(node);
        const auto memory = process.peakMemoryBytes();
        const auto started = Clock::now();
        process.requestStop();
        const auto code = process.waitForExit(std::chrono::seconds{60});
        const std::chrono::duration<double> elapsed = Clock::now() - started;
        std::cout << fmt::format("  {:<8}{:>6.0f} MB{:>8.1f} s{}\n", node,
                                 static_cast<double>(memory) / 1e6, elapsed.count(),
                                 code == 0 ? "" : "  DID NOT STOP PROPERLY");
        errors += code == 0 ? 0 : 1;
    }
    return errors == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char* argv[]) {
    double seconds = 5;
    if (argc == 3 && std::string_view{argv[1]} == "--seconds") {
        seconds = std::strtod(argv[2], nullptr);
    } else if (argc != 1) {
        seconds = 0;
    }
    if (seconds <= 0) {
        std::cerr << "Usage: cdn_load_test [--seconds <per scenario>]\n";
        return 2;
    }
    try {
        return run(std::chrono::duration<double>(seconds));
    } catch (const std::exception& error) {
        std::cerr << "fatal: " << error.what() << '\n';
        return 1;
    }
}

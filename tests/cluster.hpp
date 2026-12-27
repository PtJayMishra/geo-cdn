#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

namespace cdn::test {

/// Polls until `condition` holds; false if that takes longer than `timeout`.
template <class Condition>
[[nodiscard]] bool waitUntil(Condition condition,
                             std::chrono::milliseconds timeout = std::chrono::seconds{20}) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    return true;
}

[[nodiscard]] inline bool contains(std::string_view text, std::string_view word) {
    return text.find(word) != std::string_view::npos;
}

/// A cdn_node program running as a process of its own. Killed on destruction,
/// and also if the test program itself dies.
class NodeProcess {
public:
    /// Everything the node prints goes to the file `output`.
    NodeProcess(const std::vector<std::string>& arguments, const std::filesystem::path& output);
    ~NodeProcess();

    NodeProcess(const NodeProcess&) = delete;
    NodeProcess& operator=(const NodeProcess&) = delete;

    /// Asks for an orderly shutdown, as Ctrl+C does.
    void requestStop();
    /// Ends the process without any chance to clean up, as a crash would.
    void kill();
    /// The exit code, or nothing if it is still running after `timeout`.
    [[nodiscard]] std::optional<int> waitForExit(std::chrono::milliseconds timeout);
    [[nodiscard]] std::size_t peakMemoryBytes() const;

private:
    struct Handle;
    std::unique_ptr<Handle> handle_;
};

/// The whole CDN: "origin", "edge1", "edge2" and "router", each a real process.
/// They use the configuration files that ship with the project, changed only
/// where tests must not collide: ports, paths, faster health checks and no limits
/// per client, because all visitors come from this computer. Everything lives in a temporary directory.
class Cluster {
public:
    static constexpr const char* kToken = "system-test-token-0123456789";
    /// Sets the admin token for nodes started from now on. It is kToken at first.
    static void setToken(const char* token);

    Cluster();
    ~Cluster();

    Cluster(const Cluster&) = delete;
    Cluster& operator=(const Cluster&) = delete;

    /// Creates or replaces a file of the website.
    void publish(const std::filesystem::path& relative, std::string_view content) const;

    /// May be changed until the node is started.
    [[nodiscard]] nlohmann::json& config(const std::string& node) { return configs_.at(node); }

    /// Starts all nodes and returns once the router uses both edges.
    void startAll();
    /// Returns once the node accepts connections. Throws if it does not get there.
    void start(const std::string& node);
    [[nodiscard]] NodeProcess& process(const std::string& node) { return *processes_.at(node); }

    [[nodiscard]] std::uint16_t port(const std::string& node) const;
    [[nodiscard]] std::uint16_t httpsPort() const;
    [[nodiscard]] const std::filesystem::path& directory() const { return directory_; }

    /// What the node has printed since its last start.
    [[nodiscard]] std::string output(const std::string& node) const;

private:
    void choosePorts();

    std::filesystem::path directory_;
    std::map<std::string, nlohmann::json> configs_;
    std::map<std::string, std::unique_ptr<NodeProcess>> processes_;
};

[[nodiscard]] std::string readFile(const std::filesystem::path& path);

}  // namespace cdn::test

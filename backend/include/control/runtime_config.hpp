#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include <nlohmann/json_fwd.hpp>

#include "common/logger.hpp"
#include "network/http_reply.hpp"

namespace cdn::control {

/// Settings that replace those of the configuration file while the node runs. They
/// come as {"version": 7, "<role>": {...}} and are kept in a file, so that the node
/// starts with them the next time, also if nobody is there to send them. Thread-safe.
class RuntimeConfig {
public:
    /// Checks the settings, then puts them into force. Throws common::ConfigError
    /// without having changed anything.
    using Apply = std::function<void(const nlohmann::json& settings)>;

    /// `section` is the key of the settings. Without a `stateFile` nothing is kept.
    RuntimeConfig(std::string section, std::string stateFile, Apply apply,
                  common::LoggerPtr logger);

    /// Applies what the file holds. If that is not possible, says so in the log and
    /// leaves the settings as they are: a node with old settings is better than none.
    void restore();

    enum class Result { Applied, Outdated };
    /// Outdated means that a later version is in force. Throws common::ConfigError if
    /// the document is not valid; the message says why.
    Result set(const nlohmann::json& document);

    /// Zero while the settings of the configuration file are in force.
    [[nodiscard]] std::int64_t version() const;

private:
    void save(const nlohmann::json& document) const;

    const std::string section_;
    const std::string stateFile_;
    const Apply apply_;
    const common::LoggerPtr logger_;
    mutable std::mutex mutex_;
    std::int64_t version_ = 0;
};

/// PUT /cdn/config. Answers 200 with the version, 409 if a later one is in force, and
/// 422 with the reason if the settings are not valid.
[[nodiscard]] network::Handler makeConfigHandler(std::shared_ptr<RuntimeConfig> runtime);

}  // namespace cdn::control

#include "control/runtime_config.hpp"

#include <exception>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#include "common/config.hpp"

namespace cdn::control {

using common::ConfigError;
using nlohmann::json;

namespace {

std::filesystem::path pathOf(const std::string& utf8) {
    return {std::u8string(utf8.begin(), utf8.end())};
}

std::int64_t versionIn(const json& document, const std::string& section) {
    if (!document.is_object() || document.size() != 2 || !document.contains("version") ||
        !document.contains(section)) {
        throw ConfigError("expected an object with 'version' and '" + section + "'");
    }
    const auto& version = document["version"];
    if (!version.is_number_integer() || version < 1 || version > (std::int64_t{1} << 53)) {
        throw ConfigError("'version' must be a positive integer");
    }
    return version.get<std::int64_t>();
}

}  // namespace

RuntimeConfig::RuntimeConfig(std::string section, std::string stateFile, Apply apply,
                             common::LoggerPtr logger)
    : section_(std::move(section)),
      stateFile_(std::move(stateFile)),
      apply_(std::move(apply)),
      logger_(std::move(logger)) {}

void RuntimeConfig::restore() {
    if (stateFile_.empty()) {
        return;
    }
    std::ifstream file(pathOf(stateFile_), std::ios::binary);
    if (!file) {
        return;  // Nothing has been received yet.
    }
    try {
        const auto document = json::parse(file);
        const auto version = versionIn(document, section_);
        const std::scoped_lock lock(mutex_);
        apply_(document[section_]);
        version_ = version;
        logger_->info("using configuration version {} from {}", version, stateFile_);
    } catch (const std::exception& error) {
        logger_->error("cannot use {}, starting with the configuration file: {}", stateFile_,
                       error.what());
    }
}

RuntimeConfig::Result RuntimeConfig::set(const json& document) {
    const auto version = versionIn(document, section_);
    const std::scoped_lock lock(mutex_);
    if (version < version_) {
        return Result::Outdated;
    }
    apply_(document[section_]);
    version_ = version;
    logger_->info("using configuration version {}", version);
    try {
        save(document);
    } catch (const std::exception& error) {
        // In force all the same; whoever sent it will notice after a restart.
        logger_->error("cannot save the configuration: {}", error.what());
    }
    return Result::Applied;
}

std::int64_t RuntimeConfig::version() const {
    const std::scoped_lock lock(mutex_);
    return version_;
}

/// Writes a new file and then renames it, so that a crash leaves the old one intact.
void RuntimeConfig::save(const json& document) const {
    if (stateFile_.empty()) {
        return;
    }
    const auto path = pathOf(stateFile_);
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path());
    }
    auto temporary = path;
    temporary += ".tmp";
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    file << document.dump(2) << '\n';
    file.close();
    if (!file) {
        throw std::runtime_error("cannot write " + temporary.string());
    }
    std::filesystem::rename(temporary, path);
}

network::Handler makeConfigHandler(std::shared_ptr<RuntimeConfig> runtime) {
    return [runtime = std::move(runtime)](
               const network::Request& request,
               const network::RequestContext&) -> boost::asio::awaitable<network::Reply> {
        using network::http::status;
        const auto document = json::parse(request.body(), nullptr, false);
        if (document.is_discarded()) {
            co_return network::makeErrorReply(request, status::bad_request, "not valid JSON");
        }
        try {
            const auto result = runtime->set(document);
            co_return network::makeJsonReply(
                request, result == RuntimeConfig::Result::Applied ? status::ok : status::conflict,
                {{"version", runtime->version()}});
        } catch (const ConfigError& error) {
            co_return network::makeErrorReply(request, status::unprocessable_entity, error.what());
        }
    };
}

}  // namespace cdn::control

#pragma once

#include <memory>
#include <string>

#include <spdlog/logger.h>

#include "common/config.hpp"

namespace cdn::common {

using LoggerPtr = std::shared_ptr<spdlog::logger>;

/// Builds a thread-safe logger writing to the console and, if configured, a
/// size-rotated file. It is passed to components explicitly, not kept global.
[[nodiscard]] LoggerPtr createLogger(const std::string& name, const LoggingConfig& config);

}  // namespace cdn::common

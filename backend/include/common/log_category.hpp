#pragma once

#include <spdlog/common.h>

namespace cdn::common {

/// Says what a message is about, so that logs can be filtered. Passed to the logger
/// in place of a source location, which this project does not use:
/// logger->log(kOriginLog, spdlog::level::warn, ...). Without one it is "server".
inline constexpr spdlog::source_loc kOriginLog{"", 0, "origin"};
inline constexpr spdlog::source_loc kCacheLog{"", 0, "cache"};
inline constexpr spdlog::source_loc kEdgeLog{"", 0, "edge"};
/// One line per request. LogBuffer gets the same facts in a structured form.
inline constexpr spdlog::source_loc kAccessLog{"", 0, "access"};

}  // namespace cdn::common

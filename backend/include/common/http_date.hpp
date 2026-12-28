#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace cdn::common {

/// "Sun, 06 Nov 1994 08:49:37 GMT", independent of the process locale.
[[nodiscard]] std::string formatHttpDate(std::chrono::sys_seconds time);

/// Parses the format above. The two obsolete HTTP date formats give nullopt,
/// which callers treat as an absent header.
[[nodiscard]] std::optional<std::chrono::sys_seconds> parseHttpDate(std::string_view text);

}  // namespace cdn::common

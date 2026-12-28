#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "api/error.hpp"
#include "api/router.hpp"

namespace cdn::api {

/// Query parameters that several lists have in common. Problems are collected.

[[nodiscard]] inline std::int64_t readLimit(const Call& call, ApiError::Fields& problems) {
    const auto limit = call.query.number("limit", 50);
    if (!limit || *limit < 1 || *limit > 200) {
        problems.emplace("limit", "must be a number from 1 to 200");
        return 1;
    }
    return static_cast<std::int64_t>(*limit);
}

/// Nothing if the parameter is absent or empty.
[[nodiscard]] inline std::optional<std::string> readOptional(const Call& call,
                                                             const std::string& name) {
    const auto text = call.query.text(name);
    return text.empty() || text.find('\0') != std::string::npos ? std::nullopt
                                                                : std::optional(text);
}

/// A pattern for LIKE that finds the text anywhere; "%" if there is nothing to look for.
[[nodiscard]] inline std::string readSearch(const Call& call, ApiError::Fields& problems) {
    const auto text = call.query.text("search");
    if (text.size() > 200 || text.find('\0') != std::string::npos) {
        problems.emplace("search", "is not valid");
        return "%";
    }
    std::string pattern = "%";
    for (const char c : text) {
        if (c == '%' || c == '_' || c == '\\') {
            pattern += '\\';
        }
        pattern += c;
    }
    return pattern.size() > 1 ? pattern + "%" : pattern;
}

[[nodiscard]] inline ApiError invalidTime() {
    return invalid({{"from", "from and to must be times such as 2026-12-31T12:00:00Z"}});
}

}  // namespace cdn::api

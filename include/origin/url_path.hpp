#pragma once

#include <filesystem>
#include <string_view>
#include <variant>

namespace cdn::origin {

enum class PathError {
    Malformed,  ///< Bad encoding, traversal, or characters no safe path contains.
    Hidden,     ///< Well formed, but names something that is never served.
};

/// Converts a URL path (without query) to a path relative to the content root.
/// Purely lexical. "/" yields an empty path; a trailing slash is dropped.
[[nodiscard]] std::variant<std::filesystem::path, PathError> toRelativePath(std::string_view urlPath);

}  // namespace cdn::origin

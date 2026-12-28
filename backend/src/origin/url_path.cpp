#include "origin/url_path.hpp"

#include <charconv>
#include <exception>
#include <optional>
#include <string>

namespace cdn::origin {
namespace {

/// Decodes one path segment, refusing any byte that could change its meaning
/// once it reaches the file system.
std::optional<std::string> decodeSegment(std::string_view encoded) {
    std::string decoded;
    decoded.reserve(encoded.size());
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        char c = encoded[i];
        if (c == '%') {
            const auto digits = encoded.substr(i + 1, 2);
            unsigned char value = 0;
            const auto [end, error] =
                std::from_chars(digits.data(), digits.data() + digits.size(), value, 16);
            if (digits.size() != 2 || error != std::errc{} || end != digits.data() + 2) {
                return std::nullopt;
            }
            c = static_cast<char>(value);
            i += 2;
        }
        // An encoded slash or a backslash would add segments after they were
        // checked; a colon selects a drive or alternate data stream on Windows.
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7F || c == '/' || c == '\\' || c == ':') {
            return std::nullopt;
        }
        decoded.push_back(c);
    }
    return decoded;
}

}  // namespace

std::variant<std::filesystem::path, PathError> toRelativePath(std::string_view urlPath) {
    if (urlPath.empty() || urlPath.front() != '/') {
        return PathError::Malformed;
    }
    urlPath.remove_prefix(1);

    std::filesystem::path result;
    bool hidden = false;
    while (!urlPath.empty()) {
        const auto slash = urlPath.find('/');
        const auto segment = decodeSegment(urlPath.substr(0, slash));
        urlPath.remove_prefix(slash == std::string_view::npos ? urlPath.size() : slash + 1);

        // Empty segments ("//") are refused too: echoed in a redirect they
        // would be read as another host.
        if (!segment || segment->empty() || *segment == "." || *segment == "..") {
            return PathError::Malformed;
        }
        hidden = hidden || segment->front() == '.';
        try {
            result /= std::filesystem::path(std::u8string(segment->begin(), segment->end()));
        } catch (const std::exception&) {
            return PathError::Malformed;  // Not valid UTF-8.
        }
    }
    if (hidden) {
        return PathError::Hidden;
    }
    return result;
}

}  // namespace cdn::origin

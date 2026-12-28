#include "network/conditional.hpp"

#include "common/http_date.hpp"

namespace cdn::network {
namespace {

std::string_view withoutWeakPrefix(std::string_view etag) {
    return etag.starts_with("W/") ? etag.substr(2) : etag;
}

/// If-None-Match uses weak comparison, so any W/ prefix is ignored.
bool matchesEtag(std::string_view header, std::string_view etag) {
    etag = withoutWeakPrefix(etag);
    while (!header.empty()) {
        const auto comma = header.find(',');
        auto candidate = header.substr(0, comma);
        header.remove_prefix(comma == std::string_view::npos ? header.size() : comma + 1);

        const auto first = candidate.find_first_not_of(" \t");
        if (first == std::string_view::npos) {
            continue;
        }
        candidate = withoutWeakPrefix(
            candidate.substr(first, candidate.find_last_not_of(" \t") - first + 1));
        if (candidate == "*" || (!etag.empty() && candidate == etag)) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool isNotModified(const Request& request, const http::fields& head) {
    // If-Modified-Since only counts when If-None-Match is absent (RFC 9110).
    if (const auto it = request.find(http::field::if_none_match); it != request.end()) {
        return matchesEtag(it->value(), head[http::field::etag]);
    }
    if (const auto it = request.find(http::field::if_modified_since); it != request.end()) {
        const auto since = common::parseHttpDate(it->value());
        const auto modified = common::parseHttpDate(head[http::field::last_modified]);
        return since && modified && *modified <= *since;
    }
    return false;
}

}  // namespace cdn::network

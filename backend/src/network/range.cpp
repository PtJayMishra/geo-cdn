#include "network/range.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <optional>

#include <boost/beast/core/string.hpp>
#include <boost/beast/http/empty_body.hpp>

namespace cdn::network {
namespace {

std::optional<std::uint64_t> number(std::string_view digits) {
    if (digits.empty() ||
        !std::ranges::all_of(digits, [](char c) { return c >= '0' && c <= '9'; })) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    return error == std::errc{} ? value : std::numeric_limits<std::uint64_t>::max();
}

/// If-Range: the part is only wanted if the client's other parts still fit.
bool isSameVersion(const Request& request, const http::fields& head) {
    const auto it = request.find(http::field::if_range);
    if (it == request.end()) {
        return true;
    }
    const std::string_view wanted = it->value();
    const std::string_view etag = head[http::field::etag];
    const std::string_view modified = head[http::field::last_modified];
    // A weak ETag does not promise identical bytes and never matches here.
    return !wanted.empty() && !wanted.starts_with("W/") && (wanted == etag || wanted == modified);
}

}  // namespace

RangeDecision evaluateRange(const Request& request, const http::fields& head, std::uint64_t size) {
    using Kind = RangeDecision::Kind;
    constexpr std::string_view unit = "bytes=";
    std::string_view text = request[http::field::range];
    if (request.method() != http::verb::get || request.count(http::field::range) != 1 ||
        text.size() <= unit.size() ||
        !boost::beast::iequals(text.substr(0, unit.size()), unit) || !isSameVersion(request, head)) {
        return {};
    }
    text.remove_prefix(unit.size());
    const auto dash = text.find('-');
    if (dash == std::string_view::npos) {
        return {};
    }
    const auto first = number(text.substr(0, dash));
    const auto last = number(text.substr(dash + 1));
    if (dash == 0) {  // "-500" means the last 500 bytes.
        if (!last) {
            return {};
        }
        if (*last == 0 || size == 0) {
            return {Kind::Unsatisfiable, 0, 0};
        }
        return {Kind::Part, size - std::min(*last, size), size - 1};
    }
    if (!first || (!last && dash + 1 != text.size()) || (last && *last < *first)) {
        return {};
    }
    if (*first >= size) {
        return {Kind::Unsatisfiable, 0, 0};
    }
    return {Kind::Part, *first, std::min(last.value_or(size - 1), size - 1)};
}

std::string contentRange(const RangeDecision& range, std::uint64_t size) {
    const auto total = "/" + std::to_string(size);
    return range.kind == RangeDecision::Kind::Part
               ? "bytes " + std::to_string(range.first) + "-" + std::to_string(range.last) + total
               : "bytes *" + total;
}

Reply makeUnsatisfiableReply(const Request& request, std::uint64_t size) {
    http::response<http::empty_body> response{http::status::range_not_satisfiable,
                                              request.version()};
    response.set(http::field::server, "cdn");
    response.set(http::field::content_range,
                 contentRange({RangeDecision::Kind::Unsatisfiable, 0, 0}, size));
    response.content_length(0);
    response.keep_alive(request.keep_alive());
    return response;
}

}  // namespace cdn::network

#include "cache/cache_policy.hpp"

#include <algorithm>
#include <charconv>
#include <optional>

#include <boost/beast/core/string.hpp>

#include "common/http_date.hpp"

namespace cdn::cache {
namespace {

namespace http = network::http;
using boost::beast::iequals;
using std::chrono::seconds;

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

/// Calls `visit` for each element of a comma-separated header, over all lines.
/// Commas inside quoted strings do not separate.
template <class Visitor>
void forEachElement(const http::fields& head, http::field name, Visitor visit) {
    const auto [first, last] = head.equal_range(name);
    for (auto it = first; it != last; ++it) {
        std::string_view rest = it->value();
        while (!rest.empty()) {
            bool quoted = false;
            std::size_t end = 0;
            for (; end < rest.size() && (quoted || rest[end] != ','); ++end) {
                quoted ^= rest[end] == '"';
            }
            if (const auto element = trim(rest.substr(0, end)); !element.empty()) {
                visit(element);
            }
            rest.remove_prefix(std::min(end + 1, rest.size()));
        }
    }
}

/// Anything unreadable counts as zero, that is, already stale.
seconds parseSeconds(std::string_view text) {
    constexpr std::int64_t max = 1LL << 31;
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
        text = text.substr(1, text.size() - 2);
    }
    if (text.empty() || !std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; })) {
        return seconds{0};
    }
    std::int64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return seconds{error == std::errc{} ? std::min(value, max) : max};
}

bool hasCacheableStatus(unsigned status) {
    constexpr unsigned statuses[]{200, 203, 301, 308, 404, 410};
    return std::ranges::find(statuses, status) != std::end(statuses);
}

std::string joinedValue(const http::fields& fields, std::string_view name) {
    std::string joined;
    const auto [first, last] = fields.equal_range(name);
    for (auto it = first; it != last; ++it) {
        joined += std::string_view{it->value()};
        joined += '\n';
    }
    return joined;
}

constexpr Policy kForbidden{.forbidden = true};

}  // namespace

Policy evaluatePolicy(unsigned status, const http::fields& head, std::chrono::sys_seconds now) {
    bool forbidden = false;
    bool noCache = false;
    Policy policy;
    std::optional<seconds> maxAge;
    std::optional<seconds> sharedMaxAge;
    forEachElement(head, http::field::cache_control, [&](std::string_view directive) {
        const auto equals = directive.find('=');
        const auto name = trim(directive.substr(0, equals));
        const auto value =
            equals == std::string_view::npos ? "" : trim(directive.substr(equals + 1));
        if (iequals(name, "no-store") || iequals(name, "private")) {
            forbidden = true;
        } else if (iequals(name, "no-cache")) {
            noCache = true;
        } else if (iequals(name, "must-revalidate") || iequals(name, "proxy-revalidate")) {
            policy.mustRevalidate = true;
        } else if (iequals(name, "max-age")) {
            maxAge = std::min(parseSeconds(value), maxAge.value_or(seconds::max()));
        } else if (iequals(name, "s-maxage")) {
            sharedMaxAge = std::min(parseSeconds(value), sharedMaxAge.value_or(seconds::max()));
        }
    });
    // A cookie is meant for one visitor.
    if (forbidden || !hasCacheableStatus(status) || head.count(http::field::set_cookie) > 0) {
        return kForbidden;
    }
    bool variesOnEverything = false;
    forEachElement(head, http::field::vary,
                   [&](std::string_view name) { variesOnEverything |= name == "*"; });
    if (variesOnEverything) {
        return kForbidden;
    }

    policy.stated = true;
    if (noCache) {
        policy.mustRevalidate = true;
    } else if (sharedMaxAge) {
        policy.lifetime = *sharedMaxAge;
        policy.mustRevalidate = true;  // s-maxage implies proxy-revalidate.
    } else if (maxAge) {
        policy.lifetime = *maxAge;
    } else if (const auto expires = head.find(http::field::expires); expires != head.end()) {
        const auto date = common::parseHttpDate(head[http::field::date]).value_or(now);
        const auto until = common::parseHttpDate(expires->value()).value_or(date);
        policy.lifetime = std::max(until - date, seconds{0});
    } else {
        policy.stated = false;
    }
    if (const auto age = head.find(http::field::age); age != head.end()) {
        policy.age = parseSeconds(age->value());
    }
    // An entry that is stale at once is only useful if it can be revalidated.
    policy.hasValidator =
        head.count(http::field::etag) > 0 || head.count(http::field::last_modified) > 0;
    policy.storable =
        policy.stated && (policy.lifetime > policy.age || policy.hasValidator);
    return policy;
}

Policy overridePolicy(Policy policy, unsigned status, std::optional<seconds> ttl,
                      std::optional<seconds> defaultTtl) {
    if (!ttl && !policy.stated) {
        ttl = defaultTtl;
    }
    if (!ttl || policy.forbidden || status >= 400) {
        return policy;
    }
    policy.lifetime = *ttl;
    policy.age = seconds{0};  // The time counts from here.
    policy.storable = *ttl > seconds{0} || policy.hasValidator;
    return policy;
}

std::vector<std::pair<std::string, std::string>> varyValues(const http::fields& responseHead,
                                                            const network::Request& request) {
    std::vector<std::pair<std::string, std::string>> values;
    forEachElement(responseHead, http::field::vary, [&](std::string_view name) {
        values.emplace_back(name, joinedValue(request, name));
    });
    return values;
}

bool matchesVary(const CacheEntry& entry, const network::Request& request) {
    return std::ranges::all_of(entry.vary, [&](const auto& stored) {
        return joinedValue(request, stored.first) == stored.second;
    });
}

}  // namespace cdn::cache

#include "cache/cache_entry.hpp"

#include <algorithm>
#include <stdexcept>

#include <openssl/evp.h>

namespace cdn::cache {

std::chrono::seconds CacheEntry::age(std::chrono::sys_seconds now) const {
    // The clock may have been set back since the entry was stored.
    return initialAge + std::max(now - storedAt, std::chrono::seconds{0});
}

std::size_t CacheEntry::size() const {
    constexpr std::size_t overhead = 512;
    std::size_t total = overhead + body->size() + (gzip ? gzip->size() : 0) +
                        (brotli ? brotli->size() : 0);
    for (const auto& field : head) {
        total += field.name_string().size() + field.value().size() + 64;
    }
    for (const auto& [name, value] : vary) {
        total += name.size() + value.size() + 64;
    }
    return total;
}

std::chrono::sys_seconds currentTime() {
    return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
}

std::string sha256(std::string_view data) {
    std::string digest(32, '\0');
    unsigned int length = 0;
    if (EVP_Digest(data.data(), data.size(), reinterpret_cast<unsigned char*>(digest.data()),
                   &length, EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("SHA-256 failed");
    }
    return digest;
}

namespace {

std::string keyFor(std::string_view host, std::string_view target) {
    std::string text{host};
    std::ranges::transform(text, text.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    text += '\n';  // Cannot occur in either part.
    text += target;

    constexpr std::string_view digits = "0123456789abcdef";
    std::string key;
    for (const char c : sha256(text)) {
        const auto byte = static_cast<unsigned char>(c);
        key += digits[byte >> 4];
        key += digits[byte & 15];
    }
    return key;
}

}  // namespace

std::string cacheKey(const network::Request& request) {
    return keyFor(request[network::http::field::host], request.target());
}

std::optional<std::string> cacheKeyForUrl(std::string_view url) {
    const auto scheme = url.find("://");
    if (scheme == std::string_view::npos ||
        (url.substr(0, scheme) != "http" && url.substr(0, scheme) != "https")) {
        return std::nullopt;
    }
    url = url.substr(scheme + 3);
    url = url.substr(0, url.find('#'));  // Browsers do not send the fragment.
    const auto host = url.substr(0, url.find_first_of("/?"));
    if (host.empty()) {
        return std::nullopt;
    }
    std::string target{url.substr(host.size())};
    if (!target.starts_with('/')) {
        target.insert(0, 1, '/');
    }
    return keyFor(host, target);
}

}  // namespace cdn::cache

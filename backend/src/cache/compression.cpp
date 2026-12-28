#include "cache/compression.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <optional>

#include <boost/beast/core/string.hpp>
#include <brotli/encode.h>
#include <zlib.h>

namespace cdn::cache {
namespace {

namespace http = network::http;
using boost::beast::iequals;
using Body = std::shared_ptr<const std::string>;

/// Larger bodies would keep their first client waiting noticeably.
constexpr std::size_t kMaxBytes = 4 * 1024 * 1024;
constexpr int kGzipLevel = 6;
constexpr int kBrotliQuality = 5;

Body gzip(const std::string& body) {
    z_stream stream{};
    // 16 on top of the window size selects the gzip format.
    if (deflateInit2(&stream, kGzipLevel, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        return nullptr;
    }
    std::string out(deflateBound(&stream, static_cast<uLong>(body.size())), '\0');
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(body.data()));  // Only read.
    stream.avail_in = static_cast<uInt>(body.size());
    stream.next_out = reinterpret_cast<Bytef*>(out.data());
    stream.avail_out = static_cast<uInt>(out.size());
    const int result = deflate(&stream, Z_FINISH);
    out.resize(stream.total_out);
    deflateEnd(&stream);
    return result == Z_STREAM_END ? std::make_shared<const std::string>(std::move(out)) : nullptr;
}

Body brotli(const std::string& body) {
    std::size_t size = BrotliEncoderMaxCompressedSize(body.size());
    std::string out(size, '\0');
    if (BrotliEncoderCompress(kBrotliQuality, BROTLI_DEFAULT_WINDOW, BROTLI_MODE_TEXT, body.size(),
                              reinterpret_cast<const std::uint8_t*>(body.data()), &size,
                              reinterpret_cast<std::uint8_t*>(out.data())) != BROTLI_TRUE) {
        return nullptr;
    }
    out.resize(size);
    return std::make_shared<const std::string>(std::move(out));
}

/// A saving below a tenth is not worth storing and decompressing.
Body ifSmaller(Body compressed, std::size_t original) {
    return compressed && compressed->size() < original - original / 10 ? std::move(compressed)
                                                                        : nullptr;
}

/// The weight after ";q=", from 0 to 1000; anything unreadable counts as 0.
int parseWeight(std::string_view parameters) {
    const auto q = parameters.find("q=");
    if (q == std::string_view::npos) {
        return 1000;
    }
    const auto text = parameters.substr(q + 2);
    double weight = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), weight);
    return error == std::errc{} && weight >= 0 && weight <= 1 ? static_cast<int>(weight * 1000) : 0;
}

}  // namespace

bool isCompressible(const CacheEntry& entry, const common::CompressionConfig& options) {
    const auto size = entry.body->size();
    if (!(options.gzip || options.brotli) || entry.status != 200 || size < options.minBytes || size > kMaxBytes ||
        entry.head.count(http::field::content_encoding) > 0) {
        return false;
    }
    const auto [first, last] = entry.head.equal_range(http::field::cache_control);
    if (std::any_of(first, last, [](const auto& field) {
            const std::string_view value = field.value();
            return value.find("no-transform") != std::string_view::npos;
        })) {
        return false;
    }
    std::string_view type = entry.head[http::field::content_type];
    type = type.substr(0, type.find_first_of("; "));
    constexpr std::array<std::string_view, 7> types{
        "application/json",       "application/javascript", "application/xml", "application/wasm",
        "application/manifest+json", "application/rss+xml", "image/svg+xml"};
    return (type.size() > 5 && iequals(type.substr(0, 5), "text/")) ||
           std::ranges::any_of(types, [&](auto known) { return iequals(type, known); });
}

void addCompressedBodies(CacheEntry& entry, const common::CompressionConfig& options) {
    const auto size = entry.body->size();
    entry.gzip = options.gzip ? ifSmaller(gzip(*entry.body), size) : nullptr;
    entry.brotli = options.brotli ? ifSmaller(brotli(*entry.body), size) : nullptr;
}

Encoding chooseEncoding(const network::Request& request, const CacheEntry& entry) {
    std::optional<int> gzipWeight;
    std::optional<int> brotliWeight;
    int otherWeight = 0;  // For codings not listed, set by "*".
    const auto [first, last] = request.equal_range(http::field::accept_encoding);
    for (auto it = first; it != last; ++it) {
        std::string_view rest = it->value();
        while (!rest.empty()) {
            auto item = rest.substr(0, rest.find(','));
            rest.remove_prefix(std::min(item.size() + 1, rest.size()));
            item.remove_prefix(std::min(item.find_first_not_of(" \t"), item.size()));
            const auto name = item.substr(0, item.find_first_of("; \t"));
            const int weight = parseWeight(item.substr(name.size()));
            if (iequals(name, "gzip") || iequals(name, "x-gzip")) {
                gzipWeight = weight;
            } else if (iequals(name, "br")) {
                brotliWeight = weight;
            } else if (name == "*") {
                otherWeight = weight;
            }
        }
    }
    const int gzip = entry.gzip ? gzipWeight.value_or(otherWeight) : 0;
    const int brotli = entry.brotli ? brotliWeight.value_or(otherWeight) : 0;
    if (brotli > 0 && brotli >= gzip) {
        return Encoding::Brotli;
    }
    return gzip > 0 ? Encoding::Gzip : Encoding::Identity;
}

}  // namespace cdn::cache

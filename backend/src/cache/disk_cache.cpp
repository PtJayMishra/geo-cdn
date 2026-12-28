#include "cache/disk_cache.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <system_error>

#include "common/config.hpp"

namespace cdn::cache {
namespace {

namespace fs = std::filesystem;

/// First bytes of the content; change it whenever the layout below changes.
constexpr std::string_view kFormat = "CDN3";
constexpr std::size_t kChecksumBytes = 32;
constexpr std::string_view kTemporary = ".tmp";
/// More than any URL that fits into a request, plus the few other values.
constexpr std::uint64_t kMaxSummaryBytes = 2 * 1024 * 1024;

class Writer {
public:
    void number(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            data_ += static_cast<char>(value >> (8 * i) & 0xFF);
        }
    }
    void text(std::string_view value) {
        number(value.size());
        data_ += value;
    }
    void raw(std::string_view value) { data_ += value; }
    [[nodiscard]] const std::string& data() const { return data_; }

private:
    std::string data_;
};

class Reader {
public:
    explicit Reader(std::string_view data) : rest_(data) {}

    std::uint64_t number() {
        const auto bytes = raw(8);
        std::uint64_t value = 0;
        for (int i = 0; i < 8; ++i) {
            value |= std::uint64_t{static_cast<unsigned char>(bytes[i])} << (8 * i);
        }
        return value;
    }
    std::string_view text() { return raw(number()); }
    std::string_view raw(std::uint64_t size) {
        if (size > rest_.size()) {
            throw std::runtime_error("cache file is truncated");
        }
        const auto result = rest_.substr(0, size);
        rest_.remove_prefix(size);
        return result;
    }

private:
    std::string_view rest_;
};

std::uint64_t toNumber(std::chrono::sys_seconds time) {
    return static_cast<std::uint64_t>(time.time_since_epoch().count());
}

std::chrono::sys_seconds toTime(std::uint64_t number) {
    return std::chrono::sys_seconds{std::chrono::seconds{static_cast<std::int64_t>(number)}};
}

std::string encodeSummary(const ObjectInfo& info) {
    Writer out;
    out.text(info.url);
    out.number(info.status);
    out.text(info.contentType);
    out.number(toNumber(info.storedAt));
    out.number(toNumber(info.expiresAt));
    out.number(info.bodyBytes);
    return out.data();
}

ObjectInfo decodeSummary(std::string_view data) {
    Reader in(data);
    ObjectInfo info;
    info.url = in.text();
    info.status = static_cast<unsigned>(in.number());
    info.contentType = in.text();
    info.storedAt = toTime(in.number());
    info.expiresAt = toTime(in.number());
    info.bodyBytes = in.number();
    return info;
}

/// The summary comes first, so that the index can be built without reading bodies.
std::string encode(const CacheEntry& entry) {
    Writer out;
    out.raw(kFormat);
    out.text(encodeSummary(describe(entry)));
    out.text(entry.reason);
    out.number(static_cast<std::uint64_t>(entry.initialAge.count()));
    out.number(static_cast<std::uint64_t>(entry.lifetime.count()));
    out.number(entry.mustRevalidate ? 1 : 0);
    out.number(static_cast<std::uint64_t>(std::distance(entry.head.begin(), entry.head.end())));
    for (const auto& field : entry.head) {
        out.text(field.name_string());
        out.text(field.value());
    }
    out.number(entry.vary.size());
    for (const auto& [name, value] : entry.vary) {
        out.text(name);
        out.text(value);
    }
    out.text(*entry.body);
    // No compressed form of a body is empty, so empty can stand for "none".
    out.text(entry.gzip ? *entry.gzip : std::string{});
    out.text(entry.brotli ? *entry.brotli : std::string{});
    return out.data();
}

CacheEntry decode(std::string_view data) {
    using std::chrono::seconds;
    Reader in(data);
    if (in.raw(kFormat.size()) != kFormat) {
        throw std::runtime_error("cache file has another format");
    }
    CacheEntry entry;
    auto summary = decodeSummary(in.text());
    entry.url = std::move(summary.url);
    entry.status = summary.status;
    entry.storedAt = summary.storedAt;
    entry.reason = in.text();
    entry.savedAt = entry.storedAt;
    entry.initialAge = seconds{static_cast<std::int64_t>(in.number())};
    entry.lifetime = seconds{static_cast<std::int64_t>(in.number())};
    entry.mustRevalidate = in.number() != 0;
    for (auto count = in.number(); count > 0; --count) {
        const auto name = in.text();
        entry.head.insert(name, in.text());
    }
    for (auto count = in.number(); count > 0; --count) {
        const auto name = in.text();
        entry.vary.emplace_back(name, in.text());
    }
    entry.body = std::make_shared<const std::string>(in.text());
    for (auto* compressed : {&entry.gzip, &entry.brotli}) {
        if (const auto text = in.text(); !text.empty()) {
            *compressed = std::make_shared<const std::string>(text);
        }
    }
    return entry;
}

/// Reads only the beginning of a cache file. Throws if that is not possible.
ObjectInfo readSummary(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::string start(kChecksumBytes + kFormat.size() + 8, '\0');
    file.read(start.data(), static_cast<std::streamsize>(start.size()));
    Reader in(start);
    static_cast<void>(in.raw(kChecksumBytes));
    if (!file || in.raw(kFormat.size()) != kFormat) {
        throw std::runtime_error("cache file has another format");
    }
    const auto size = in.number();
    if (size > kMaxSummaryBytes) {
        throw std::runtime_error("cache file is damaged");
    }
    std::string summary(static_cast<std::size_t>(size), '\0');
    file.read(summary.data(), static_cast<std::streamsize>(summary.size()));
    if (!file) {
        throw std::runtime_error("cache file is truncated");
    }
    return decodeSummary(summary);
}

bool isKey(std::string_view name) {
    return name.size() == 64 && std::ranges::all_of(name, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

}  // namespace

DiskCache::DiskCache(fs::path directory, std::size_t capacity)
    : directory_(std::move(directory)), index_(capacity) {
    struct Found {
        fs::file_time_type written;
        std::string key;
        std::size_t size;
        ObjectInfo info;
    };
    std::vector<Found> found;
    try {
        fs::create_directories(directory_);
        for (const auto& file : fs::directory_iterator(directory_)) {
            if (!file.is_regular_file()) {
                continue;
            }
            const auto name = file.path().filename().u8string();
            std::string key(name.begin(), name.end());
            if (isKey(key)) {
                ObjectInfo info;
                try {
                    info = readSummary(file.path());
                } catch (const std::runtime_error&) {
                    fs::remove(file.path());  // Damaged, or written by another version.
                    continue;
                }
                found.push_back({file.last_write_time(), key, file.file_size(), std::move(info)});
            } else if (key.ends_with(kTemporary) &&
                       isKey(std::string_view{key}.substr(0, key.size() - kTemporary.size()))) {
                fs::remove(file.path());  // Left by a crash in the middle of a write.
            }
        }
    } catch (const fs::filesystem_error& error) {
        throw common::ConfigError(std::string("cannot use cache.directory: ") + error.what());
    }
    std::ranges::sort(found, {}, &Found::written);
    for (const auto& file : found) {
        for (const auto& evicted : index_.put(file.key, {file.size, file.info}, file.size)) {
            deleteFile(evicted);
        }
    }
}

fs::path DiskCache::pathFor(const std::string& key) const { return directory_ / key; }

void DiskCache::deleteFile(const std::string& key) const {
    std::error_code ignored;
    fs::remove(pathFor(key), ignored);
}

std::size_t DiskCache::sizeOf(const std::string& key) const {
    const std::scoped_lock lock(mutex_);
    const auto* const file = index_.get(key);
    return file ? file->size : 0;
}

std::pair<std::size_t, std::size_t> DiskCache::usage() const {
    const std::scoped_lock lock(mutex_);
    return {index_.used(), index_.count()};
}

std::shared_ptr<CacheEntry> DiskCache::load(const std::string& key) {
    if (!contains(key)) {
        return nullptr;
    }
    try {
        std::ifstream file(pathFor(key), std::ios::binary | std::ios::ate);
        const auto size = file ? static_cast<std::streamoff>(file.tellg()) : 0;
        std::string data(static_cast<std::size_t>(std::max<std::streamoff>(size, 0)), '\0');
        file.seekg(0);
        file.read(data.data(), static_cast<std::streamsize>(data.size()));
        const std::string_view all = data;
        if (file && all.size() > kChecksumBytes &&
            sha256(all.substr(kChecksumBytes)) == all.substr(0, kChecksumBytes)) {
            return std::make_shared<CacheEntry>(decode(all.substr(kChecksumBytes)));
        }
    } catch (const std::exception&) {
        // Unreadable in some other way: treated like a failed checksum.
    }
    remove(key);
    return nullptr;
}

void DiskCache::store(const std::string& key, const CacheEntry& entry) {
    const auto content = encode(entry);
    const auto checksum = sha256(content);
    const auto path = pathFor(key);
    auto temporary = path;
    temporary += kTemporary;

    std::vector<std::string> evicted;
    {
        const std::scoped_lock lock(mutex_);
        const auto size = checksum.size() + content.size();
        evicted = index_.put(key, {size, describe(entry)}, size);
    }
    for (const auto& old : evicted) {
        deleteFile(old);
    }
    if (std::ranges::find(evicted, key) != evicted.end()) {
        return;  // Larger than the whole cache.
    }

    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    file << checksum << content;
    file.close();
    std::error_code error;
    if (file) {
        fs::rename(temporary, path, error);
    }
    if (!file || error) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        remove(key);
        throw std::runtime_error("cannot write cache file " + path.string());
    }
}

void DiskCache::resize(std::size_t capacity) {
    std::vector<std::string> evicted;
    {
        const std::scoped_lock lock(mutex_);
        evicted = index_.resize(capacity);
    }
    for (const auto& key : evicted) {
        deleteFile(key);
    }
}

void DiskCache::clear() {
    std::vector<std::string> keys;
    {
        const std::scoped_lock lock(mutex_);
        keys = index_.clear();
    }
    for (const auto& key : keys) {
        deleteFile(key);
    }
}

void DiskCache::removePath(const std::string& path) {
    std::vector<std::string> keys;
    {
        const std::scoped_lock lock(mutex_);
        index_.forEach([&](const std::string& key, const File& file) {
            if (hasPath(file.info.url, path)) {
                keys.push_back(key);
            }
        });
    }
    for (const auto& key : keys) {
        remove(key);
    }
}

void DiskCache::remove(const std::string& key) {
    {
        const std::scoped_lock lock(mutex_);
        index_.erase(key);
    }
    deleteFile(key);
}

}  // namespace cdn::cache

#pragma once

#include <cstddef>
#include <filesystem>
#include <mutex>
#include <string>
#include <utility>

#include "cache/cache_entry.hpp"
#include "cache/lru_cache.hpp"

namespace cdn::cache {

/// Entries as files, one each, surviving restarts. Every file carries a
/// checksum, and a damaged one is dropped rather than served. Methods block on
/// the disk; all but contains(), sizeOf() and usage() must be called from one thread at a time.
class DiskCache {
public:
    /// Creates the directory if needed and indexes what it already holds.
    /// Files that the cache did not write are left alone. Throws
    /// common::ConfigError if the directory cannot be used.
    DiskCache(std::filesystem::path directory, std::size_t capacity);

    [[nodiscard]] std::shared_ptr<CacheEntry> load(const std::string& key);
    /// Throws std::runtime_error if the file cannot be written.
    void store(const std::string& key, const CacheEntry& entry);
    void remove(const std::string& key);
    void clear();

    /// Answers from the index without touching the disk. Thread-safe.
    [[nodiscard]] bool contains(const std::string& key) const { return sizeOf(key) > 0; }

    /// Size of the file, or zero if there is none. Thread-safe.
    [[nodiscard]] std::size_t sizeOf(const std::string& key) const;

    /// Bytes and number of files. Thread-safe.
    [[nodiscard]] std::pair<std::size_t, std::size_t> usage() const;

private:
    [[nodiscard]] std::filesystem::path pathFor(const std::string& key) const;
    void deleteFile(const std::string& key) const;

    std::filesystem::path directory_;
    mutable std::mutex mutex_;
    mutable LruCache<std::size_t> index_;  ///< Values are file sizes.
};

}  // namespace cdn::cache

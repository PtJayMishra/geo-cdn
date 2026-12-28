#pragma once

#include <cstddef>
#include <iterator>
#include <list>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cdn::cache {

/// Map bounded by total size that evicts what was used least recently. All
/// operations are O(1) per entry. Not thread-safe.
template <class Value>
class LruCache {
public:
    explicit LruCache(std::size_t capacity) : capacity_(capacity) {}

    /// Inserts or replaces, and returns the keys evicted to make room. A value
    /// larger than the whole capacity is not kept and counts as evicted.
    std::vector<std::string> put(const std::string& key, Value value, std::size_t size) {
        erase(key);
        if (size > capacity_) {
            return {key};
        }
        auto evicted = makeRoomFor(size);
        items_.push_front({key, std::move(value), size});
        index_.emplace(key, items_.begin());
        used_ += size;
        return evicted;
    }

    /// Returns the keys evicted because they no longer fit.
    std::vector<std::string> resize(std::size_t capacity) {
        capacity_ = capacity;
        return makeRoomFor(0);
    }

    /// Marks the entry as just used. Null if absent; valid until the next change.
    Value* get(const std::string& key) {
        const auto it = index_.find(key);
        if (it == index_.end()) {
            return nullptr;
        }
        items_.splice(items_.begin(), items_, it->second);
        return &it->second->value;
    }

    /// Calls visit(key, value) for every entry without marking it as used.
    template <class Visitor>
    void forEach(Visitor visit) const {
        for (const auto& item : items_) {
            visit(item.key, item.value);
        }
    }

    void erase(const std::string& key) {
        if (const auto it = index_.find(key); it != index_.end()) {
            const auto item = it->second;
            used_ -= item->size;
            index_.erase(it);
            items_.erase(item);
        }
    }

    /// Removes everything and returns the keys that were present.
    std::vector<std::string> clear() {
        std::vector<std::string> keys;
        for (auto& item : items_) {
            keys.push_back(std::move(item.key));
        }
        index_.clear();
        items_.clear();
        used_ = 0;
        return keys;
    }

    [[nodiscard]] std::size_t used() const noexcept { return used_; }
    [[nodiscard]] std::size_t count() const noexcept { return items_.size(); }

private:
    std::vector<std::string> makeRoomFor(std::size_t size) {
        std::vector<std::string> evicted;
        while (used_ + size > capacity_) {
            evicted.push_back(items_.back().key);
            erase(evicted.back());
        }
        return evicted;
    }

    struct Item {
        std::string key;
        Value value;
        std::size_t size;
    };

    std::size_t capacity_;
    std::size_t used_ = 0;
    std::list<Item> items_;  ///< Most recently used first.
    std::unordered_map<std::string, typename std::list<Item>::iterator> index_;
};

}  // namespace cdn::cache

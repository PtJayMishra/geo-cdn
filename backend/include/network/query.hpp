#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace cdn::network {

/// The parameters after the '?' of a request target, decoded. If a name occurs
/// more than once, the first one counts.
class Query {
public:
    explicit Query(std::string_view target);

    [[nodiscard]] std::string text(const std::string& name) const;  ///< "" if absent.
    /// `fallback` if absent; nothing if it is not a whole number from 0 to 2^63 - 1.
    [[nodiscard]] std::optional<std::uint64_t> number(const std::string& name,
                                                      std::uint64_t fallback) const;

private:
    std::map<std::string, std::string> values_;
};

}  // namespace cdn::network

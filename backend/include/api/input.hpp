#pragma once

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "api/error.hpp"

namespace cdn::api {

/// True for IP addresses that the platform must not connect to: link-local, multicast
/// and 0.0.0.0. False for names.
[[nodiscard]] bool isForbiddenAddress(const std::string& host);

/// Reads the JSON object a client sent. Problems are collected, so that a form can
/// show all of them at once; finish() throws if there were any. Until then the
/// values returned for invalid fields are empty.
class Input {
public:
    /// Throws a 400 if `body` is not a JSON object. Unknown fields are problems.
    Input(std::string_view body, std::initializer_list<std::string_view> known);

    /// For an object inside another one.
    [[nodiscard]] static Input inside(const nlohmann::json& object,
                                      std::initializer_list<std::string_view> known);

    /// Surrounding spaces are removed. Lengths are in bytes.
    std::string text(const std::string& field, std::size_t min, std::size_t max);
    /// Like text(), but exactly as it was sent.
    std::string secret(const std::string& field, std::size_t min, std::size_t max);
    std::string email(const std::string& field);
    std::string oneOf(const std::string& field, const std::vector<std::string>& allowed);
    bool boolean(const std::string& field);
    std::int64_t integer(const std::string& field, std::int64_t min, std::int64_t max);
    /// Nothing if the value is null.
    std::optional<std::int64_t> optionalInteger(const std::string& field, std::int64_t min,
                                                std::int64_t max);
    /// A host name or IP address. Not a link-local address: under one of those, cloud
    /// providers offer secrets to every program on the machine.
    std::string host(const std::string& field);
    std::vector<std::string> subsetOf(const std::string& field,
                                      const std::vector<std::string>& allowed);
    /// The value itself, or null if it is absent.
    [[nodiscard]] const nlohmann::json& raw(const std::string& field) const;

    void problem(const std::string& field, const std::string& message);
    /// Takes over the problems of an object inside this one, as "field.inner".
    void include(const std::string& field, const Input& inner);
    void finish() const;

private:
    Input() = default;
    void checkFields(std::initializer_list<std::string_view> known);

    nlohmann::json object_;
    ApiError::Fields problems_;
};

}  // namespace cdn::api

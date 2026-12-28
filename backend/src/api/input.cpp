#include "api/input.hpp"

#include <algorithm>
#include <cstdint>

#include <boost/asio/ip/address.hpp>

namespace cdn::api {

using nlohmann::json;

namespace {

bool isOneOf(const json& value, const std::vector<std::string>& texts) {
    return value.is_string() &&
           std::ranges::find(texts, value.get_ref<const std::string&>()) != texts.end();
}

}  // namespace

bool isForbiddenAddress(const std::string& host) {
    boost::system::error_code error;
    auto address = boost::asio::ip::make_address(host, error);
    if (error) {
        return false;
    }
    if (address.is_v6() && address.to_v6().is_v4_mapped()) {
        address = boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, address.to_v6());
    }
    if (address.is_v4()) {
        const auto bytes = address.to_v4().to_bytes();
        return (bytes[0] == 169 && bytes[1] == 254) || address.is_unspecified() ||
               address.is_multicast();
    }
    return address.to_v6().is_link_local() || address.is_unspecified() || address.is_multicast();
}

Input::Input(std::string_view body, std::initializer_list<std::string_view> known)
    : object_(json::parse(body, nullptr, false)) {
    if (!object_.is_object()) {
        throw badRequest("the request body must be a JSON object");
    }
    checkFields(known);
}

Input Input::inside(const json& object, std::initializer_list<std::string_view> known) {
    Input input;
    // If it is none, every field that is read will be reported as missing.
    input.object_ = object.is_object() ? object : json::object();
    input.checkFields(known);
    return input;
}

void Input::checkFields(std::initializer_list<std::string_view> known) {
    for (const auto& item : object_.items()) {
        if (std::ranges::find(known, std::string_view{item.key()}) == known.end()) {
            problem(item.key(), "is not known");
        }
    }
}

const json& Input::raw(const std::string& field) const {
    static const json null;
    const auto it = object_.find(field);
    return it == object_.end() ? null : *it;
}

std::string Input::secret(const std::string& field, std::size_t min, std::size_t max) {
    const auto& value = raw(field);
    if (!value.is_string()) {
        problem(field, value.is_null() ? "is required" : "must be a text");
        return "";
    }
    auto text = value.get<std::string>();
    if (text.size() < min) {
        problem(field, min == 1 ? "is required"
                                : "must have at least " + std::to_string(min) + " characters");
    } else if (text.size() > max) {
        problem(field, "must have at most " + std::to_string(max) + " characters");
    } else if (text.find('\0') != std::string::npos) {
        problem(field, "contains a character that is not allowed");  // PostgreSQL refuses it.
    } else {
        return text;
    }
    return "";
}

std::string Input::text(const std::string& field, std::size_t min, std::size_t max) {
    if (const auto it = object_.find(field); it != object_.end() && it->is_string()) {
        auto text = it->get<std::string>();
        const auto first = text.find_first_not_of(" \t\r\n");
        text = first == std::string::npos
                   ? ""
                   : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
        *it = text;
    }
    return secret(field, min, max);
}

std::string Input::email(const std::string& field) {
    auto address = text(field, 1, 254);
    // Whether it exists only a message can tell; this finds typing errors.
    const auto at = address.find('@');
    if (!address.empty() &&
        (at == 0 || at == std::string::npos || at + 1 == address.size() ||
         address.find('@', at + 1) != std::string::npos ||
         std::ranges::any_of(address, [](unsigned char c) { return c <= ' ' || c == 0x7F; }))) {
        problem(field, "is not a valid address");
        return "";
    }
    return address;
}

std::string Input::oneOf(const std::string& field, const std::vector<std::string>& allowed) {
    const auto& value = raw(field);
    if (!isOneOf(value, allowed)) {
        std::string list;
        for (const auto& name : allowed) {
            list += (list.empty() ? "" : ", ") + name;
        }
        problem(field, "must be one of: " + list);
        return "";
    }
    return value.get<std::string>();
}

bool Input::boolean(const std::string& field) {
    const auto& value = raw(field);
    if (!value.is_boolean()) {
        problem(field, "must be true or false");
        return false;
    }
    return value.get<bool>();
}

std::int64_t Input::integer(const std::string& field, std::int64_t min, std::int64_t max) {
    const auto& value = raw(field);
    // Checked before reading it, because large numbers would be cut off silently.
    const bool fits = value.is_number_integer() &&
                      (!value.is_number_unsigned() ||
                       value.get<std::uint64_t>() <= static_cast<std::uint64_t>(INT64_MAX));
    if (!fits || value.get<std::int64_t>() < min || value.get<std::int64_t>() > max) {
        problem(field, "must be a whole number from " + std::to_string(min) + " to " +
                           std::to_string(max));
        return min;
    }
    return value.get<std::int64_t>();
}

std::optional<std::int64_t> Input::optionalInteger(const std::string& field, std::int64_t min,
                                                   std::int64_t max) {
    return raw(field).is_null() ? std::nullopt : std::optional(integer(field, min, max));
}

std::string Input::host(const std::string& field) {
    const auto name = text(field, 1, 253);
    if (name.empty()) {
        return "";
    }
    if (!std::ranges::all_of(name, [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '.' || c == '_' || c == ':' || c == '-';
        })) {
        problem(field, "is not a valid host name or address");
    } else if (isForbiddenAddress(name)) {
        problem(field, "is an address that is not allowed here");
    } else {
        return name;
    }
    return "";
}

void Input::include(const std::string& field, const Input& inner) {
    for (const auto& [name, message] : inner.problems_) {
        problem(field + "." + name, message);
    }
}

std::vector<std::string> Input::subsetOf(const std::string& field,
                                         const std::vector<std::string>& allowed) {
    std::vector<std::string> chosen;
    const auto& value = raw(field);
    if (!value.is_array() || value.empty()) {
        problem(field, "must be a list with at least one entry");
        return chosen;
    }
    for (const auto& item : value) {
        if (!isOneOf(item, allowed)) {
            problem(field, "contains an entry that is not allowed");
            return {};
        }
        if (!isOneOf(item, chosen)) {
            chosen.push_back(item.get<std::string>());
        }
    }
    return chosen;
}

void Input::problem(const std::string& field, const std::string& message) {
    problems_.emplace(field, message);
}

void Input::finish() const {
    if (!problems_.empty()) {
        throw invalid(problems_);
    }
}

}  // namespace cdn::api

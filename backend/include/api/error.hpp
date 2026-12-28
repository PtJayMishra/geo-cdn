#pragma once

#include <map>
#include <stdexcept>
#include <string>
#include <utility>

#include "network/http_reply.hpp"

namespace cdn::api {

/// An error that is told to the client in the form the API promises:
/// {"error": {"code": ..., "message": ..., "fields": {...}}}.
class ApiError : public std::runtime_error {
public:
    using Fields = std::map<std::string, std::string>;  ///< Problem by field.

    ApiError(network::http::status status, std::string code, const std::string& message,
             Fields fields = {})
        : std::runtime_error(message),
          status(status),
          code(std::move(code)),
          fields(std::move(fields)) {}

    network::http::status status;
    std::string code;
    Fields fields;
};

[[nodiscard]] inline ApiError badRequest(const std::string& message) {
    return {network::http::status::bad_request, "bad_request", message};
}
[[nodiscard]] inline ApiError unauthenticated(const std::string& message = "please log in") {
    return {network::http::status::unauthorized, "unauthenticated", message};
}
[[nodiscard]] inline ApiError forbidden(const std::string& message) {
    return {network::http::status::forbidden, "forbidden", message};
}
[[nodiscard]] inline ApiError notFound(const std::string& what) {
    return {network::http::status::not_found, "not_found", what + " does not exist"};
}
[[nodiscard]] inline ApiError conflict(const std::string& message) {
    return {network::http::status::conflict, "conflict", message};
}
[[nodiscard]] inline ApiError invalid(ApiError::Fields fields) {
    return {network::http::status::unprocessable_entity, "validation_failed",
            "some values are not valid", std::move(fields)};
}
[[nodiscard]] inline ApiError unavailable(const std::string& message) {
    return {network::http::status::service_unavailable, "unavailable", message};
}

}  // namespace cdn::api

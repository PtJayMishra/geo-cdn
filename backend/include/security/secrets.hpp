#pragma once

#include <string>
#include <string_view>

namespace cdn::security {

/// 256 random bits as 64 hex digits, for session tokens, links and keys.
[[nodiscard]] std::string randomToken();

/// SHA-256 in hex. Random tokens are stored as this. It is too fast for passwords,
/// which can be guessed; use hashPassword() for them.
[[nodiscard]] std::string fingerprint(std::string_view secret);

/// Argon2id in the usual "$argon2id$..." form, with a random salt. Deliberately
/// slow, and it needs 19 MiB of memory.
[[nodiscard]] std::string hashPassword(std::string_view password);

/// False if the password is wrong or `hash` cannot be read.
[[nodiscard]] bool verifyPassword(std::string_view password, const std::string& hash);

/// Takes as long as verifyPassword(). For accounts that do not exist: a quick
/// answer would reveal that.
void pretendToVerify(std::string_view password);

}  // namespace cdn::security

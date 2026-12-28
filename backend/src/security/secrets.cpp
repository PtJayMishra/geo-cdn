#include "security/secrets.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/rand.h>

#include "cache/cache_entry.hpp"

namespace cdn::security {
namespace {

using Bytes = std::vector<unsigned char>;

/// The minimum that OWASP recommends for Argon2id with one lane.
struct Cost {
    std::uint32_t memoryKiB = 19'456;
    std::uint32_t passes = 2;
    std::uint32_t lanes = 1;
};
constexpr std::size_t kSaltBytes = 16;
constexpr std::size_t kHashBytes = 32;

std::string toHex(std::span<const unsigned char> bytes) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string hex;
    for (const auto byte : bytes) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    return hex;
}

/// Without the padding, as the format wants it.
std::string toBase64(const Bytes& bytes) {
    std::string text(4 * ((bytes.size() + 2) / 3) + 1, '\0');
    const int size = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(text.data()), bytes.data(),
                                     static_cast<int>(bytes.size()));
    text.resize(static_cast<std::size_t>(size));
    text.resize(text.find_last_not_of('=') + 1);
    return text;
}

Bytes fromBase64(std::string text) {
    const std::size_t size = text.size() * 3 / 4;
    while (text.size() % 4 != 0) {
        text += '=';
    }
    Bytes bytes(text.size());
    if (EVP_DecodeBlock(bytes.data(), reinterpret_cast<const unsigned char*>(text.data()),
                        static_cast<int>(text.size())) < 0) {
        return {};
    }
    bytes.resize(size);
    return bytes;
}

Bytes argon2id(std::string_view password, const Bytes& salt, Cost cost, std::size_t size) {
    // Fetched once: this searches OpenSSL's tables.
    static EVP_KDF* const algorithm = EVP_KDF_fetch(nullptr, "ARGON2ID", nullptr);
    const std::unique_ptr<EVP_KDF_CTX, decltype(&EVP_KDF_CTX_free)> context(
        algorithm ? EVP_KDF_CTX_new(algorithm) : nullptr, &EVP_KDF_CTX_free);
    if (!context) {
        throw std::runtime_error("Argon2id needs OpenSSL 3.2 or later");
    }
    const std::array parameters{
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD,
                                          const_cast<char*>(password.data()), password.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT,
                                          const_cast<unsigned char*>(salt.data()), salt.size()),
        OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ITER, &cost.passes),
        OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_LANES, &cost.lanes),
        OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_MEMCOST, &cost.memoryKiB),
        OSSL_PARAM_construct_end()};
    Bytes hash(size);
    if (EVP_KDF_derive(context.get(), hash.data(), hash.size(), parameters.data()) != 1) {
        throw std::runtime_error("Argon2id failed");
    }
    return hash;
}

Bytes randomBytes(std::size_t size) {
    Bytes bytes(size);
    if (RAND_bytes(bytes.data(), static_cast<int>(size)) != 1) {
        throw std::runtime_error("no random numbers available");
    }
    return bytes;
}

}  // namespace

std::string randomToken() { return toHex(randomBytes(32)); }

std::string fingerprint(std::string_view secret) {
    const auto digest = cache::sha256(secret);
    return toHex({reinterpret_cast<const unsigned char*>(digest.data()), digest.size()});
}

std::string hashPassword(std::string_view password) {
    const Cost cost;
    const auto salt = randomBytes(kSaltBytes);
    return "$argon2id$v=19$m=" + std::to_string(cost.memoryKiB) +
           ",t=" + std::to_string(cost.passes) + ",p=" + std::to_string(cost.lanes) + "$" +
           toBase64(salt) + "$" + toBase64(argon2id(password, salt, cost, kHashBytes));
}

bool verifyPassword(std::string_view password, const std::string& hash) {
    Cost cost;
    std::array<char, 65> salt{};
    std::array<char, 129> expected{};
    if (std::sscanf(hash.c_str(), "$argon2id$v=19$m=%u,t=%u,p=%u$%64[A-Za-z0-9+/]$%128[A-Za-z0-9+/]",
                    &cost.memoryKiB, &cost.passes, &cost.lanes, salt.data(),
                    expected.data()) != 5 ||
        cost.memoryKiB > 1024 * 1024 || cost.passes > 100 || cost.lanes != 1) {
        return false;
    }
    const auto wanted = fromBase64(expected.data());
    if (wanted.size() < 16) {
        return false;
    }
    const auto actual = argon2id(password, fromBase64(salt.data()), cost, wanted.size());
    return CRYPTO_memcmp(actual.data(), wanted.data(), wanted.size()) == 0;
}

void pretendToVerify(std::string_view password) {
    static const std::string hash = hashPassword("nobody has this password");
    static_cast<void>(verifyPassword(password, hash));
}

}  // namespace cdn::security

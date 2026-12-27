#pragma once

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include "common/config.hpp"

namespace cdn::test {

/// Writes a new key and a self-signed certificate for it, valid for one hour.
inline common::TlsConfig makeCertificate(const std::filesystem::path& directory,
                                         const std::string& name) {
    std::filesystem::create_directories(directory);
    common::TlsConfig config;
    config.certificate = (directory / (name + ".crt")).string();
    config.privateKey = (directory / (name + ".key")).string();
    const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(EVP_EC_gen("P-256"),
                                                                  &EVP_PKEY_free);
    const std::unique_ptr<X509, decltype(&X509_free)> certificate(X509_new(), &X509_free);
    X509_set_version(certificate.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(certificate.get()), 1);
    X509_gmtime_adj(X509_getm_notBefore(certificate.get()), -60);
    X509_gmtime_adj(X509_getm_notAfter(certificate.get()), 3600);
    X509_set_pubkey(certificate.get(), key.get());
    X509_sign(certificate.get(), key.get(), EVP_sha256());

    // Through memory, because OpenSSL cannot safely share a FILE with the C
    // library of another toolchain.
    const auto write = [](const std::string& path, auto print) {
        const std::unique_ptr<BIO, decltype(&BIO_free)> memory(BIO_new(BIO_s_mem()), &BIO_free);
        print(memory.get());
        char* data = nullptr;
        const auto size = BIO_get_mem_data(memory.get(), &data);
        std::ofstream(path, std::ios::binary) << std::string(data, static_cast<std::size_t>(size));
    };
    write(config.certificate, [&](BIO* out) { PEM_write_bio_X509(out, certificate.get()); });
    write(config.privateKey, [&](BIO* out) {
        PEM_write_bio_PrivateKey(out, key.get(), nullptr, nullptr, 0, nullptr, nullptr);
    });
    return config;
}

}  // namespace cdn::test

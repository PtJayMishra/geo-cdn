#include "network/tls.hpp"

#include <openssl/ssl.h>

namespace cdn::network {

std::shared_ptr<boost::asio::ssl::context> makeTlsContext(const common::TlsConfig& config) {
    namespace ssl = boost::asio::ssl;
    auto context = std::make_shared<ssl::context>(ssl::context::tls_server);
    SSL_CTX_set_min_proto_version(context->native_handle(), TLS1_2_VERSION);
    boost::system::error_code error;
    context->use_certificate_chain_file(config.certificate, error);
    if (error) {
        throw common::ConfigError("cannot use certificate " + config.certificate + ": " +
                                  error.message());
    }
    // Also fails if the key does not match the certificate.
    context->use_private_key_file(config.privateKey, ssl::context::pem, error);
    if (error) {
        throw common::ConfigError("cannot use private key " + config.privateKey + ": " +
                                  error.message());
    }
    return context;
}

}  // namespace cdn::network

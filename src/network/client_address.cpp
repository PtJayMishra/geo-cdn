#include "network/client_address.hpp"

namespace cdn::network {

std::string clientKey(const boost::asio::ip::address& address) {
    namespace ip = boost::asio::ip;
    if (address.is_v4()) {
        const auto bytes = address.to_v4().to_bytes();
        return {bytes.begin(), bytes.end()};
    }
    const auto v6 = address.to_v6();
    if (v6.is_v4_mapped()) {
        return clientKey(ip::make_address_v4(ip::v4_mapped, v6));
    }
    const auto bytes = v6.to_bytes();
    return {bytes.begin(), bytes.begin() + 8};
}

}  // namespace cdn::network

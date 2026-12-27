#pragma once

#include <string>

#include <boost/asio/ip/address.hpp>

namespace cdn::network {

/// Identifies the client behind an address for limits that apply per client. IPv6
/// addresses in the same /64 count as one, because a single customer usually
/// holds all of them.
[[nodiscard]] std::string clientKey(const boost::asio::ip::address& address);

}  // namespace cdn::network

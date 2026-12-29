#pragma once
#include <asio/ip/address_v4.hpp>
#include <cstdint>
#include <optional>
#include <string>

namespace acecode::daemon {
// The private IPv4 network phones share with this computer.
struct LanNetwork {
    asio::ip::address_v4 ip;
    uint32_t mask = 0;

    bool contains(asio::ip::address_v4 address) const;
    bool operator==(const LanNetwork& other) const { return ip == other.ip && mask == other.mask; }
};

std::optional<LanNetwork> lan_network();

// What the owner calls this computer, shown on the phone.
std::string computer_name();

// "name.local", which the system answers over multicast DNS on whatever address
// it has. Empty when this computer has no usable name.
std::string lan_host_name();
} // namespace acecode::daemon

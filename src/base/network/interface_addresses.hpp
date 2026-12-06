#pragma once

#include <string>
#include <vector>

namespace acecode::network {

// IPv4 addresses (dotted text) of this computer's network interfaces that are up,
// loopback included. Empty when the system call fails.
std::vector<std::string> local_ipv4_addresses();

} // namespace acecode::network

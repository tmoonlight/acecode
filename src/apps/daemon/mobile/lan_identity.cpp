#include "lan_identity.hpp"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#ifdef __APPLE__
#include <SystemConfiguration/SystemConfiguration.h>
#else
#include <unistd.h>
#endif
#include <memory>
#include <string_view>

namespace acecode::daemon {
namespace {
bool private_ip(uint32_t ip) {
    return ip >> 24 == 10 || ip >> 20 == 0xac1 || ip >> 16 == 0xc0a8;
}

#ifdef __APPLE__
// Wired and wireless interfaces, never tunnels or virtual machine bridges.
bool physical(std::string_view name) { return name.substr(0,2) == "en"; }

std::string take_string(CFStringRef value) {
    if (!value) return {};
    char buffer[512] = {};
    const bool copied = CFStringGetCString(value,buffer,sizeof(buffer),kCFStringEncodingUTF8);
    CFRelease(value);
    return copied ? std::string(buffer) : std::string();
}
#else
bool physical(std::string_view name) {
    return name.substr(0,2) == "en" || name.substr(0,3) == "eth" || name.substr(0,2) == "wl";
}
#endif
} // namespace

bool LanNetwork::contains(asio::ip::address_v4 address) const {
    return private_ip(address.to_uint()) && (address.to_uint() & mask) == (ip.to_uint() & mask);
}

std::optional<LanNetwork> lan_network() {
    ifaddrs* raw = nullptr;
    if (getifaddrs(&raw) != 0) return {};
    std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> list(raw, freeifaddrs);
    for (auto* item = list.get(); item; item = item->ifa_next) {
        if (!item->ifa_addr || !item->ifa_netmask || item->ifa_addr->sa_family != AF_INET ||
            !(item->ifa_flags & IFF_UP) || !(item->ifa_flags & IFF_RUNNING) ||
            !physical(item->ifa_name)) continue;
        const auto ip = ntohl(reinterpret_cast<sockaddr_in*>(item->ifa_addr)->sin_addr.s_addr);
        const auto mask = ntohl(reinterpret_cast<sockaddr_in*>(item->ifa_netmask)->sin_addr.s_addr);
        if (mask && private_ip(ip)) return LanNetwork{asio::ip::address_v4(ip),mask};
    }
    return {};
}

#ifdef __APPLE__
std::string computer_name() {
    auto name = take_string(SCDynamicStoreCopyComputerName(nullptr,nullptr));
    return name.empty() || name.size() > 80 ? std::string("Mac") : name;
}

std::string lan_host_name() {
    const auto name = take_string(SCDynamicStoreCopyLocalHostName(nullptr));
    if (name.empty() || name.size() > 63 || name.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != std::string::npos) return {};
    return name + ".local";
}
#else
std::string computer_name() {
    char name[256] = {};
    return ::gethostname(name,sizeof(name) - 1) != 0 || !*name || std::string_view(name).size() > 80
        ? std::string("Linux") : std::string(name);
}

// Whether a .local name is published depends on the distribution's mDNS setup.
std::string lan_host_name() { return {}; }
#endif
} // namespace acecode::daemon

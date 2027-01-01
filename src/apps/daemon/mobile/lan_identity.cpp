#include "lan_identity.hpp"
#ifdef _WIN32
#include "utils/encoding.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <algorithm>
#include <set>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#ifdef __APPLE__
#include <SystemConfiguration/SystemConfiguration.h>
#else
#include <unistd.h>
#endif
#endif
#include <memory>
#include <string_view>

namespace acecode::daemon {
namespace {
bool private_ip(uint32_t ip) {
    return ip >> 24 == 10 || ip >> 20 == 0xac1 || ip >> 16 == 0xc0a8;
}

#ifdef _WIN32
// Hardware addresses of the cards that are really in this computer.
std::set<std::string> card_addresses() {
    MIB_IF_TABLE2* raw = nullptr;
    if (::GetIfTable2(&raw) != NO_ERROR) return {};
    const std::unique_ptr<MIB_IF_TABLE2, decltype(&::FreeMibTable)> table(raw, ::FreeMibTable);
    std::set<std::string> cards;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const auto& row = table->Table[i];
        if (!row.InterfaceAndOperStatusFlags.HardwareInterface || !row.PhysicalAddressLength ||
            (row.Type != IF_TYPE_ETHERNET_CSMACD && row.Type != IF_TYPE_IEEE80211)) continue;
        cards.emplace(reinterpret_cast<const char*>(row.PhysicalAddress),row.PhysicalAddressLength);
    }
    return cards;
}

std::string host_name() {
    wchar_t name[256] = {};
    DWORD size = 256;
    return ::GetComputerNameExW(ComputerNamePhysicalDnsHostname,name,&size) ? wide_to_utf8(std::wstring(name,size)) : std::string();
}
#elif defined(__APPLE__)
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

// The system lists adapters in a steady order and moves the metric of a wireless
// one with its reception. Ranking by the metric would keep dropping phones.
std::optional<LanNetwork> choose_network(const std::vector<LanAdapter>& adapters) {
    const LanAdapter* best = nullptr;
    const auto rank = [](const LanAdapter& item) { return 2 * item.gateway + item.wired; };
    for (const auto& item : adapters)
        if (item.physical && item.network.mask && private_ip(item.network.ip.to_uint()) &&
            (!best || rank(item) > rank(*best))) best = &item;
    return best ? std::optional<LanNetwork>(best->network) : std::nullopt;
}

#ifdef _WIN32
std::optional<LanNetwork> lan_network() {
    constexpr ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;
    std::vector<unsigned char> buffer;
    ULONG size = 16 * 1024, status = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 3 && status == ERROR_BUFFER_OVERFLOW; ++i) {
        buffer.resize(size);
        status = ::GetAdaptersAddresses(AF_INET,flags,nullptr,reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()),&size);
    }
    if (status != NO_ERROR) return {};
    const auto cards = card_addresses();
    std::vector<LanAdapter> adapters;
    for (auto* item = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); item; item = item->Next) {
        if (item->OperStatus != IfOperStatusUp ||
            (item->IfType != IF_TYPE_ETHERNET_CSMACD && item->IfType != IF_TYPE_IEEE80211)) continue;
        // A switch or bridge over a card has the address of that card and holds
        // its IP. All other virtual adapters have an address of their own.
        const bool physical = cards.count({reinterpret_cast<const char*>(item->PhysicalAddress),item->PhysicalAddressLength}) != 0;
        for (auto* address = item->FirstUnicastAddress; address; address = address->Next) {
            if (address->Address.lpSockaddr->sa_family != AF_INET || !address->OnLinkPrefixLength || address->OnLinkPrefixLength > 32) continue;
            const auto ip = ntohl(reinterpret_cast<const sockaddr_in*>(address->Address.lpSockaddr)->sin_addr.s_addr);
            adapters.push_back({{asio::ip::address_v4(ip),~uint32_t(0) << (32 - address->OnLinkPrefixLength)},physical,
                                item->FirstGatewayAddress != nullptr,item->IfType == IF_TYPE_ETHERNET_CSMACD});
        }
    }
    return choose_network(adapters);
}

std::string computer_name() {
    const auto name = host_name();
    return name.empty() || name.size() > 80 ? std::string("Windows") : name;
}

// Windows 10 and later answer for the name of the computer themselves.
std::string lan_host_name() {
    const auto name = host_name();
    if (name.empty() || name.size() > 63 || name.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != std::string::npos) return {};
    return name + ".local";
}
#else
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
#endif // _WIN32
} // namespace acecode::daemon

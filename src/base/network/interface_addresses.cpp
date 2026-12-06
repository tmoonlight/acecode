#include "interface_addresses.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <array>
#include <utility>

namespace acecode::network {
namespace {

std::string ipv4_text(const sockaddr* address) {
    if (!address || address->sa_family != AF_INET) return {};
    std::array<char, INET_ADDRSTRLEN> text{};
    const auto* v4 = reinterpret_cast<const sockaddr_in*>(address);
    if (!inet_ntop(AF_INET, &v4->sin_addr, text.data(), text.size())) return {};
    return text.data();
}

} // namespace

std::vector<std::string> local_ipv4_addresses() {
    std::vector<std::string> result;
#ifdef _WIN32
    constexpr ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG size = 16 * 1024;
    std::vector<unsigned char> buffer;
    ULONG status = ERROR_BUFFER_OVERFLOW;
    // The adapter list can grow between the size query and the read; retry a couple of times.
    for (int attempt = 0; attempt < 3 && status == ERROR_BUFFER_OVERFLOW; ++attempt) {
        buffer.resize(size);
        status = GetAdaptersAddresses(AF_INET, flags, nullptr,
            reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
    }
    if (status != NO_ERROR) return result;
    for (auto* adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) continue;
        for (auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
            std::string text = ipv4_text(unicast->Address.lpSockaddr);
            if (!text.empty()) result.push_back(std::move(text));
        }
    }
#else
    ifaddrs* interfaces = nullptr;
    if (getifaddrs(&interfaces) != 0) return result;
    for (const ifaddrs* current = interfaces; current; current = current->ifa_next) {
        if (!(current->ifa_flags & IFF_UP)) continue;
        std::string text = ipv4_text(current->ifa_addr);
        if (!text.empty()) result.push_back(std::move(text));
    }
    freeifaddrs(interfaces);
#endif
    return result;
}

} // namespace acecode::network

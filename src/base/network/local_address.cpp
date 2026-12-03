#include "proxy_resolver.hpp"
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif
#include <algorithm>
#include <array>
#include <cstddef>
#include <vector>

namespace acecode::network {
namespace {

// 网段的地址部分 → 字节。IPv4 允许省略后面的段("169.254" = 169.254.0.0),
// macOS 的例外列表默认就带 `169.254/16` 这种写法。失败返回空。
std::vector<unsigned char> cidr_base_bytes(const std::string& base) {
    if (base.find(':') != std::string::npos) {
        std::array<unsigned char, 16> v6{};
        if (inet_pton(AF_INET6, base.c_str(), v6.data()) != 1) return {};
        return {v6.begin(), v6.end()};
    }
    std::vector<unsigned char> out;
    std::size_t start = 0;
    while (start <= base.size()) {
        // 括号防 windows.h 的 min 宏。
        const std::size_t dot = (std::min)(base.find('.', start), base.size());
        const std::string part = base.substr(start, dot - start);
        if (part.empty() || part.size() > 3 ||
            !std::all_of(part.begin(), part.end(), [](unsigned char c) { return c >= '0' && c <= '9'; })) {
            return {};
        }
        const int value = std::stoi(part);
        if (value > 255 || out.size() == 4) return {};
        out.push_back(static_cast<unsigned char>(value));
        start = dot + 1;
    }
    out.resize(4, 0);
    return out;
}

} // namespace

bool host_matches_cidr(const std::string& host, const std::string& cidr) {
    const auto slash = cidr.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= cidr.size()) return false;
    const std::string prefix_text = cidr.substr(slash + 1);
    if (prefix_text.size() > 3 ||
        !std::all_of(prefix_text.begin(), prefix_text.end(), [](unsigned char c) { return c >= '0' && c <= '9'; })) {
        return false;
    }
    const std::vector<unsigned char> base = cidr_base_bytes(cidr.substr(0, slash));
    const std::size_t prefix = static_cast<std::size_t>(std::stoi(prefix_text));
    if (base.empty() || prefix > base.size() * 8) return false;

    // 主机必须本身就是 IP 字面量,不做 DNS 解析(与浏览器相同)。
    std::string address = host;
    if (address.size() >= 2 && address.front() == '[' && address.back() == ']') {
        address = address.substr(1, address.size() - 2);
    }
    if (const auto zone = address.find('%'); zone != std::string::npos) address.resize(zone);
    std::array<unsigned char, 16> target{};
    if (inet_pton(base.size() == 4 ? AF_INET : AF_INET6, address.c_str(), target.data()) != 1) return false;

    const std::size_t whole = prefix / 8;
    if (!std::equal(base.begin(), base.begin() + static_cast<std::ptrdiff_t>(whole), target.begin())) return false;
    const std::size_t rest = prefix % 8;
    if (rest == 0) return true;
    const auto mask = static_cast<unsigned char>(0xff << (8 - rest));
    return (base[whole] & mask) == (target[whole] & mask);
}

bool is_direct_local_host(const std::string& host) {
    if (host.empty()) return false;
    auto address = host;
    if (address.front() == '[' && address.back() == ']') address = address.substr(1, address.size() - 2);
    if (const auto zone = address.find('%'); zone != std::string::npos) address.resize(zone);
    std::array<unsigned char, 16> bytes{};
    if (inet_pton(AF_INET, address.c_str(), bytes.data()) == 1) {
        return bytes[0] == 10 || bytes[0] == 127 ||
            (bytes[0] == 172 && bytes[1] >= 16 && bytes[1] <= 31) ||
            (bytes[0] == 192 && bytes[1] == 168) || (bytes[0] == 169 && bytes[1] == 254);
    }
    if (inet_pton(AF_INET6, address.c_str(), bytes.data()) == 1) {
        if ((bytes[0] & 0xfe) == 0xfc || (bytes[0] == 0xfe && (bytes[1] & 0xc0) == 0x80)) return true;
        if (std::all_of(bytes.begin(), bytes.begin() + 15, [](auto b) { return b == 0; }) && bytes[15] == 1) return true;
        if (std::all_of(bytes.begin(), bytes.begin() + 10, [](auto b) { return b == 0; }) && bytes[10] == 255 && bytes[11] == 255) {
            return is_direct_local_host(std::to_string(bytes[12]) + "." + std::to_string(bytes[13]) + "." +
                std::to_string(bytes[14]) + "." + std::to_string(bytes[15]));
        }
        return false;
    }
    return address.find('.') == std::string::npos && std::all_of(address.begin(), address.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
    });
}
} // namespace acecode::network

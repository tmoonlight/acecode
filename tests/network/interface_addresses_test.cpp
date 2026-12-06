// 覆盖 src/base/network/interface_addresses.{hpp,cpp}:列出本机已启用网卡的 IPv4 地址
// (首页天气用它判断本机是否在 10.113 网段)。

#include <gtest/gtest.h>

#include "network/interface_addresses.hpp"
#include "network/proxy_resolver.hpp"

#include <algorithm>

namespace acecode::network {

// 场景:在真实机器上列一遍网卡地址(Windows 走 GetAdaptersAddresses,其它系统走 getifaddrs)。
// 期望:每一项都是点分 IPv4 文本(没有 IPv6、没有空串),并且回环网卡的 127.0.0.1 在里面,
// 说明系统调用确实成功了,而不是失败后返回空表。
TEST(InterfaceAddresses, ListsUpIpv4AddressesIncludingLoopback) {
    const auto addresses = local_ipv4_addresses();
    for (const auto& address : addresses) {
        EXPECT_TRUE(host_matches_cidr(address, "0.0.0.0/0")) << address;
        EXPECT_EQ(address.find(':'), std::string::npos) << address;
    }
    EXPECT_NE(std::find(addresses.begin(), addresses.end(), "127.0.0.1"), addresses.end());
}

} // namespace acecode::network

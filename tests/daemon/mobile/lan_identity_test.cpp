#ifdef ACECODE_ENABLE_MOBILE_REMOTE
#include "daemon/mobile/lan_identity.hpp"
#include "utils/encoding.hpp"
#include <gtest/gtest.h>

namespace acecode::daemon {
namespace {
LanAdapter adapter(const char* ip, uint32_t mask, bool physical, bool gateway, bool wired) {
    return {{asio::ip::make_address_v4(ip), mask}, physical, gateway, wired};
}
std::string chosen(const std::vector<LanAdapter>& adapters) {
    const auto network = choose_network(adapters);
    return network ? network->ip.to_string() : std::string();
}

// 触发场景:Windows 电脑装了 Hyper-V、WSL 或虚拟机,连着 VPN,它们的虚拟网卡也是「已连接的有线网卡」、
// 也有私有地址,而且排在真网卡前面。
// 期望行为:二维码里只会是真网卡的地址;一块真网卡都没有时不监听,宁可没有局域网地址也不给手机一个连不上的。
TEST(MobileLanIdentity, NeverPicksVirtualAdapters) {
    const auto hyperv = adapter("172.27.32.1", 0xfffff000, false, false, true);
    const auto vpn = adapter("10.8.0.6", 0xffffff00, false, true, true);
    const auto card = adapter("192.168.31.49", 0xffffff00, true, true, true);
    EXPECT_EQ(chosen({hyperv, vpn, card}), "192.168.31.49");
    EXPECT_EQ(chosen({hyperv, vpn}), "");
    EXPECT_EQ(chosen({}), "");
}

// 触发场景:笔记本同时连着网线和 Wi-Fi,或者网线另一头是一台没有出口的设备。
// 期望行为:先选能上网的,其次选有线的,再按系统的顺序;公网地址和没有子网的地址不选。
TEST(MobileLanIdentity, PrefersTheNetworkThatLeadsSomewhere) {
    const auto wifi = adapter("192.168.1.20", 0xffffff00, true, true, false);
    const auto cable = adapter("192.168.1.30", 0xffffff00, true, true, true);
    const auto bench = adapter("192.168.100.1", 0xffffff00, true, false, true);
    EXPECT_EQ(chosen({wifi, cable}), "192.168.1.30");
    EXPECT_EQ(chosen({bench, wifi}), "192.168.1.20");
    EXPECT_EQ(chosen({bench}), "192.168.100.1");
    EXPECT_EQ(chosen({adapter("192.168.1.40", 0xffffff00, true, true, false), wifi}), "192.168.1.40");
    EXPECT_EQ(chosen({adapter("8.8.8.8", 0xffffff00, true, true, true)}), "");
    EXPECT_EQ(chosen({adapter("192.168.1.50", 0, true, true, true)}), "");
}

// 触发场景:用户把电脑起了中文名或带空格的名字。
// 期望行为:显示名是合法 UTF-8、不会让发给手机的 JSON 出错;.local 名字只含手机能查询的字符,否则留空。
TEST(MobileLanIdentity, NamesAreSafeToSend) {
    EXPECT_FALSE(computer_name().empty());
    EXPECT_TRUE(is_valid_utf8(computer_name()));
    const auto host = lan_host_name();
    EXPECT_EQ(host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-."), std::string::npos);
    EXPECT_TRUE(host.empty() || (host.size() > 6 && host.substr(host.size() - 6) == ".local"));
}
} // namespace
} // namespace acecode::daemon
#endif

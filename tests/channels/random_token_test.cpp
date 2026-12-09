#include <gtest/gtest.h>

#include "channels/random_token.hpp"

#include <cctype>
#include <string>

// 场景:WhatsApp 配对码、本机控制口令、配对凭据目录名都取自这个生成器(原先借用
// 旧 remote control 的 token 生成函数,随旧协议删除后挪到消息通道自己名下)。
// 期望:32 个十六进制字符,两次生成不同;配对码取前 10 位要让用户在终端照着敲,
// 所以不能出现十六进制以外的字符。
TEST(ChannelRandomToken, Is32HexCharsAndDiffersEachCall) {
    const std::string a = acecode::channels::random_hex_token();
    const std::string b = acecode::channels::random_hex_token();
    EXPECT_EQ(a.size(), 32u);
    EXPECT_NE(a, b);
    for (char c : a) {
        EXPECT_TRUE(std::isxdigit(static_cast<unsigned char>(c))) << a;
    }
}

// 覆盖用户批注的署名(src/base/platform/user_name.cpp)。
#include "platform/user_name.hpp"
#include "utils/encoding.hpp"

#include <gtest/gtest.h>

using namespace acecode;

// 场景:系统账户有中文显示名、没有显示名、显示名只有空白、两个都取不到。
// 期望:依次用显示名、登录名、登录名、"User";两头的空白和换行不进署名。
TEST(UserName, PrefersTheDisplayName) {
    EXPECT_EQ(preferred_user_name("张伟", "zhangwei"), "张伟");
    EXPECT_EQ(preferred_user_name("  张 伟 \r\n", "zhangwei"), "张 伟");
    EXPECT_EQ(preferred_user_name("", "zhangwei"), "zhangwei");
    EXPECT_EQ(preferred_user_name(" \t", "zhangwei"), "zhangwei");
    EXPECT_EQ(preferred_user_name("", ""), "User");
}

// 场景:在这台电脑上真的取一次。期望:不空、是合法的 UTF-8,第二次给的是同一个。
TEST(UserName, ReadsTheSystemAccount) {
    const auto& name = system_user_name();
    EXPECT_FALSE(name.empty());
    EXPECT_EQ(ensure_utf8(name), name);
    EXPECT_EQ(&system_user_name(), &name);
}

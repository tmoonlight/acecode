#include "platform/power_inhibitor.hpp"

#include <gtest/gtest.h>

#ifndef _WIN32
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#endif

namespace {

struct FakeBackend {
    int acquires = 0;
    int releases = 0;
    bool acquire_ok = true;
};

acecode::ActiveSessionPowerGuard make_guard(FakeBackend& backend) {
    return acecode::ActiveSessionPowerGuard(
        [&backend](std::string* error) {
            backend.acquires += 1;
            if (!backend.acquire_ok) {
                if (error) *error = "fake failure";
                return false;
            }
            return true;
        },
        [&backend] {
            backend.releases += 1;
        });
}

} // namespace

TEST(ActiveSessionPowerGuard, FirstBusyAcquiresAndLastIdleReleases) {
    FakeBackend backend;
    auto guard = make_guard(backend);

    guard.set_busy("a", true);
    EXPECT_EQ(backend.acquires, 1);
    EXPECT_EQ(backend.releases, 0);
    EXPECT_TRUE(guard.inhibitor_active());
    EXPECT_EQ(guard.busy_count(), 1u);

    guard.set_busy("b", true);
    EXPECT_EQ(backend.acquires, 1);
    EXPECT_EQ(guard.busy_count(), 2u);

    guard.set_busy("a", false);
    EXPECT_EQ(backend.releases, 0);
    EXPECT_TRUE(guard.inhibitor_active());

    guard.set_busy("b", false);
    EXPECT_EQ(backend.releases, 1);
    EXPECT_FALSE(guard.inhibitor_active());
    EXPECT_EQ(guard.busy_count(), 0u);
}

TEST(ActiveSessionPowerGuard, DuplicateBusyAndIdleAreIdempotent) {
    FakeBackend backend;
    auto guard = make_guard(backend);

    guard.set_busy("a", true);
    guard.set_busy("a", true);
    EXPECT_EQ(backend.acquires, 1);
    EXPECT_EQ(guard.busy_count(), 1u);

    guard.set_busy("missing", false);
    EXPECT_EQ(backend.releases, 0);
    EXPECT_TRUE(guard.inhibitor_active());

    guard.set_busy("a", false);
    guard.set_busy("a", false);
    EXPECT_EQ(backend.releases, 1);
    EXPECT_FALSE(guard.inhibitor_active());
}

TEST(ActiveSessionPowerGuard, ReleaseAllClearsBusySessions) {
    FakeBackend backend;
    auto guard = make_guard(backend);

    guard.set_busy("a", true);
    guard.set_busy("b", true);
    guard.release_all();

    EXPECT_EQ(backend.acquires, 1);
    EXPECT_EQ(backend.releases, 1);
    EXPECT_EQ(guard.busy_count(), 0u);
    EXPECT_FALSE(guard.inhibitor_active());
}

TEST(ActiveSessionPowerGuard, FailedAcquireDoesNotRetryUntilNextEpoch) {
    FakeBackend backend;
    backend.acquire_ok = false;
    auto guard = make_guard(backend);

    guard.set_busy("a", true);
    EXPECT_EQ(backend.acquires, 1);
    EXPECT_FALSE(guard.inhibitor_active());
    EXPECT_EQ(guard.last_error(), "fake failure");

    guard.set_busy("b", true);
    EXPECT_EQ(backend.acquires, 1);

    guard.set_busy("a", false);
    guard.set_busy("b", false);
    EXPECT_EQ(backend.releases, 0);

    backend.acquire_ok = true;
    guard.set_busy("c", true);
    EXPECT_EQ(backend.acquires, 2);
    EXPECT_TRUE(guard.inhibitor_active());
}

#ifndef _WIN32
// 场景:一轮对话几毫秒就结束,防休眠的辅助进程刚 fork 出来就被要求退出;此时本进程装着自己的 SIGTERM 处理函数(后台就是这样)。
// 期望:每次都能立刻放开。以前信号会被子进程里继承来的处理函数吞掉,release() 一直等,所有会话跟着卡住。
TEST(SystemPowerInhibitor, ReleasesAHelperThatHasBarelyStarted) {
    char folder[] = "/tmp/ace-inhibit-XXXXXX";
    ASSERT_NE(::mkdtemp(folder), nullptr);
    const auto fake = std::filesystem::path(folder) / "systemd-inhibit";
    std::ofstream(fake) << "#!/bin/sh\nexec sleep 1000\n";
    std::filesystem::permissions(fake, std::filesystem::perms::owner_all);
    const std::string path = std::getenv("PATH") ? std::getenv("PATH") : "";
    ::setenv("PATH", (std::string(folder) + ":" + path).c_str(), 1);
    const auto before = ::signal(SIGTERM, [](int) {});
    // 卡住就让整个测试进程在这里结束,而不是挂到超时。
    ::alarm(60);
    for (int i = 0; i < 300; ++i) {
        acecode::SystemPowerInhibitor inhibitor;
        std::string error;
        ASSERT_TRUE(inhibitor.acquire(&error)) << error;
        inhibitor.release();
    }
    ::alarm(0);
    ::signal(SIGTERM, before);
    ::setenv("PATH", path.c_str(), 1);
    std::filesystem::remove_all(folder);
}
#endif

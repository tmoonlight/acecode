#include <gtest/gtest.h>

#include "utils/cwd_hash.hpp"
#include "web/cwd_probe_cache.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace {
using namespace acecode;
using namespace std::chrono_literals;
using acecode::web::CwdProbe;
using acecode::web::CwdProbeCache;

// 一个可以卡住的假探测:模拟目录在连不上的网络位置时,系统调用几十秒不返回。
// 状态用 shared_ptr 持有 —— 后台探测线程可能比测试用例活得久。
struct FakeFilesystem {
    std::mutex mu;
    std::condition_variable cv;
    bool blocked = false;
    std::atomic<int> calls{0};

    CwdProbe probe(const std::string& cwd) {
        ++calls;
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [this] { return !blocked; });
        return {"resolved:" + cwd, true};
    }
    void block() {
        std::lock_guard<std::mutex> lock(mu);
        blocked = true;
    }
    void release() {
        {
            std::lock_guard<std::mutex> lock(mu);
            blocked = false;
        }
        cv.notify_all();
    }
};

CwdProbeCache make_cache(const std::shared_ptr<FakeFilesystem>& fs, std::chrono::milliseconds first_wait) {
    return CwdProbeCache(first_wait, [fs](const std::string& cwd) { return fs->probe(cwd); });
}

// 场景:侧栏每 5 秒把同一个项目目录问很多遍(列表、置顶、每个会话行各问一次)。
// 期望:缓存有效期内只真正访问一次文件系统,之后都直接用结果。
TEST(CwdProbeCache, AnswersRepeatedQuestionsFromOneFilesystemAccess) {
    auto fs = std::make_shared<FakeFilesystem>();
    auto cache = make_cache(fs, 1000ms);

    for (int index = 0; index < 50; ++index) {
        const auto result = cache.probe("D:/work/project");
        EXPECT_EQ(result.hash, "resolved:D:/work/project");
        EXPECT_TRUE(result.is_directory);
    }
    EXPECT_EQ(fs->calls.load(), 1);
    EXPECT_EQ(cache.hash("D:/work/other"), "resolved:D:/work/other");
    EXPECT_EQ(fs->calls.load(), 2);
}

// 场景:项目目录在一台连不上的共享主机上,访问它的系统调用一直不返回(实测 26 秒)。
// 期望:第一次询问最多等 first_wait(这里 50 毫秒)就返回「目录不在」,hash 用不
// 访问磁盘的那个值;之后的询问立刻返回、不再各等一遍,也不再另起探测;系统调用
// 终于返回后,结果换成真实探测到的。
// 回归:原先每次列表请求都同步探测,而且是拿着全局锁探测 —— 一个残留项目的目录
// 连不上,所有项目的会话列表一起卡 26 秒,左边一排「加载中」。
TEST(CwdProbeCache, UnreachableDirectoryIsAnsweredAsMissingWithoutWaitingForIt) {
    auto fs = std::make_shared<FakeFilesystem>();
    fs->block();
    auto cache = make_cache(fs, 50ms);
    const std::string cwd = "//offline-host/share/project";

    const auto started = std::chrono::steady_clock::now();
    const auto first = cache.probe(cwd);
    const auto first_cost = std::chrono::steady_clock::now() - started;
    EXPECT_FALSE(first.is_directory);
    EXPECT_EQ(first.hash, compute_cwd_hash_unresolved(cwd));
    EXPECT_LT(first_cost, 2s); // 远小于被卡住的时间;留足余量给慢机器

    const auto again_started = std::chrono::steady_clock::now();
    for (int index = 0; index < 100; ++index) EXPECT_FALSE(cache.probe(cwd).is_directory);
    // 100 次询问若各等 50 毫秒要 5 秒;立刻返回的话远用不了 1 秒。
    EXPECT_LT(std::chrono::steady_clock::now() - again_started, 1s);
    EXPECT_EQ(fs->calls.load(), 1);

    fs->release();
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    CwdProbe settled;
    do {
        settled = cache.probe(cwd);
        if (settled.is_directory) break;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);
    EXPECT_TRUE(settled.is_directory);
    EXPECT_EQ(settled.hash, "resolved:" + cwd);
}

// 场景:空路径(没有工作目录的会话)。
// 期望:不访问文件系统,按「不是目录」答复。
TEST(CwdProbeCache, EmptyPathNeverTouchesTheFilesystem) {
    auto fs = std::make_shared<FakeFilesystem>();
    auto cache = make_cache(fs, 1000ms);
    const auto result = cache.probe("");
    EXPECT_FALSE(result.is_directory);
    EXPECT_EQ(result.hash, compute_cwd_hash_unresolved(""));
    EXPECT_EQ(fs->calls.load(), 0);
}

// 场景:同一个路径,一次带反斜杠和大写、一次是规范写法;目录都不存在。
// 期望:不访问磁盘的 hash 与 compute_cwd_hash 对不存在路径算出的值一致 —— 探测
// 超时后用它顶替,目录真的不在时两者必须指向同一个项目目录。
TEST(CwdProbeCache, UnresolvedHashMatchesTheRealHashOfAMissingPath) {
    const std::string missing = "Q:\\ace-missing-dir-for-test\\Project\\";
    EXPECT_EQ(compute_cwd_hash_unresolved(missing), compute_cwd_hash(missing));
    EXPECT_EQ(compute_cwd_hash_unresolved(missing),
              compute_cwd_hash_unresolved("q:/ace-missing-dir-for-test/project"));
}

} // namespace

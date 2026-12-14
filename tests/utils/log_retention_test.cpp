#include "utils/log_retention.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace {

class LogRetentionTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() /
            fs::path("acecode-log-retention-" +
                     std::to_string(std::chrono::steady_clock::now()
                         .time_since_epoch().count()));
        fs::create_directories(dir_);
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    // 建一个指定大小、最后修改时间在 age 之前的文件。
    fs::path make_file(const std::string& name, std::size_t bytes,
                       std::chrono::hours age) {
        const fs::path path = dir_ / name;
        {
            std::ofstream output(path, std::ios::binary);
            output << std::string(bytes, 'x');
        }
        fs::last_write_time(path, fs::file_time_type::clock::now() - age);
        return path;
    }

    fs::path dir_;
};

// 触发场景:日志目录里有 40 天前的日志、昨天的日志,还有一个 40 天前的非日志文件
// 和一个子目录。
// 期望:只删掉过期的 *.log;没过期的日志、别的扩展名、子目录都不动。
// 回归:日志按天滚动但从不删除,本机半年攒了 5.9 GB(1051 个文件)。
// 30 天是默认保留期(LogRetentionPolicy::max_age)。
TEST_F(LogRetentionTest, RemovesOnlyExpiredLogFiles) {
    const auto old_log = make_file("daemon_2026_10_01.log", 100, std::chrono::hours(24 * 40));
    const auto recent_log = make_file("daemon_2026_12_13.log", 100, std::chrono::hours(30));
    const auto old_other = make_file("notes.txt", 100, std::chrono::hours(24 * 40));
    fs::create_directories(dir_ / "archive.log");

    const auto result = acecode::prune_log_directory(dir_);

    EXPECT_EQ(result.removed_files, 1u);
    EXPECT_EQ(result.removed_bytes, 100u);
    EXPECT_FALSE(fs::exists(old_log));
    EXPECT_TRUE(fs::exists(recent_log));
    EXPECT_TRUE(fs::exists(old_other));
    EXPECT_TRUE(fs::is_directory(dir_ / "archive.log"));
}

// 触发场景:没有一个日志过期,但总量超过上限(这里把上限调到 250 字节):
// 5 天前、3 天前、2 天前各一个 100 字节的日志,加上 1 小时前刚写过的一个。
// 期望:从最旧的开始删,删到总量不超过上限为止 —— 删掉 5 天前和 3 天前的两个,
// 剩 200 字节;最近 24 小时内写过的不会因为总量超限被删。
// 原因:某一天日志突然暴涨(本机单日到过 579 MB)时,光靠保留天数挡不住。
TEST_F(LogRetentionTest, TotalSizeCapDropsOldestButNeverRecentFiles) {
    const auto five_days = make_file("a.log", 100, std::chrono::hours(24 * 5));
    const auto three_days = make_file("b.log", 100, std::chrono::hours(24 * 3));
    const auto two_days = make_file("c.log", 100, std::chrono::hours(24 * 2));
    const auto fresh = make_file("d.log", 100, std::chrono::hours(1));

    acecode::LogRetentionPolicy policy;
    policy.max_total_bytes = 250;
    const auto result = acecode::prune_log_directory(dir_, policy);

    EXPECT_EQ(result.removed_files, 2u);
    EXPECT_FALSE(fs::exists(five_days));
    EXPECT_FALSE(fs::exists(three_days));
    EXPECT_TRUE(fs::exists(two_days));
    EXPECT_TRUE(fs::exists(fresh));

    // 上限再小,最近写过的也留着:宁可超一点,不删可能正在写的文件。
    policy.max_total_bytes = 10;
    acecode::prune_log_directory(dir_, policy);
    EXPECT_FALSE(fs::exists(two_days));
    EXPECT_TRUE(fs::exists(fresh));
}

// 触发场景:日志目录不存在(第一次启动、目录被用户删了)。
// 期望:什么都不做,不抛异常。清理是在打开日志文件的路径上调用的,不能让它
// 把日志初始化弄失败。
TEST_F(LogRetentionTest, MissingDirectoryIsNotAnError) {
    const auto result = acecode::prune_log_directory(dir_ / "no-such-dir");
    EXPECT_EQ(result.removed_files, 0u);
}

} // namespace

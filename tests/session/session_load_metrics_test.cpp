#include "session/session_load_metrics.hpp"
#include <gtest/gtest.h>

TEST(SessionLoadMetrics, NestedScopesCountReadsAndUseWarningThreshold) {
    using namespace acecode;
    auto now = std::chrono::steady_clock::time_point{};
    std::vector<std::pair<LogLevel, nlohmann::json>> logged;
    const auto clock = [&] { return now; };
    const auto sink = [&](LogLevel level, const nlohmann::json& payload) {
        logged.emplace_back(level, payload);
    };
    {
        SessionLoadTimer request("history", "synthetic", clock, sink);
        session_read_metrics().bytes += 10;
        {
            SessionLoadTimer nested("load", "synthetic", clock, sink);
            session_read_metrics().bytes += 20;
            session_read_metrics().files += 1;
            session_read_metrics().records += 2;
            now += std::chrono::milliseconds(500);
        }
        now += std::chrono::milliseconds(1);
    }
    ASSERT_EQ(logged.size(), 2u);
    EXPECT_EQ(logged[0].first, LogLevel::Dbg);
    EXPECT_EQ(logged[0].second["read_bytes"], 20);
    EXPECT_EQ(logged[1].first, LogLevel::Warn);
    EXPECT_EQ(logged[1].second["elapsed_ms"], 501);
    EXPECT_EQ(logged[1].second["read_bytes"], 30);
    EXPECT_EQ(logged[1].second["opened_files"], 1);
    EXPECT_EQ(logged[1].second["parsed_records"], 2);
    EXPECT_FALSE(logged[1].second.contains("content"));
}

TEST(SessionLoadMetrics, FailingSinkCannotInterruptRequest) {
    EXPECT_NO_THROW({
        acecode::SessionLoadTimer timer("history", "", [] {
            return std::chrono::steady_clock::now();
        }, [](acecode::LogLevel, const nlohmann::json&) { throw 1; });
    });
}

// 触发场景:界面定时轮询的操作(侧栏列表、置顶)给计时器设了 50 毫秒的静默阈值;
// 一次调用 10 毫秒就结束,另一次用了 80 毫秒。
// 期望:快的那次不写日志,慢的那次照常写。
// 回归:这类操作每天上万次,每次一行,实测 daemon 日志 99% 是它们,每天 30~50 MB,
// 而日志又从不清理。没设阈值的计时器(恢复会话、读历史)行为不变,每次都记。
TEST(SessionLoadMetrics, RoutineOperationsOnlyLogWhenSlow) {
    using namespace acecode;
    auto now = std::chrono::steady_clock::time_point{};
    std::vector<nlohmann::json> logged;
    const auto clock = [&] { return now; };
    const auto sink = [&](LogLevel, const nlohmann::json& payload) {
        logged.push_back(payload);
    };
    {
        SessionLoadTimer fast("metadata_list", "p", clock, sink);
        fast.quiet_under_ms(kRoutineSessionLoadQuietMs);
        now += std::chrono::milliseconds(10);
    }
    EXPECT_TRUE(logged.empty());
    {
        SessionLoadTimer slow("metadata_list", "p", clock, sink);
        slow.quiet_under_ms(kRoutineSessionLoadQuietMs);
        now += std::chrono::milliseconds(80);
    }
    ASSERT_EQ(logged.size(), 1u);
    EXPECT_EQ(logged[0]["elapsed_ms"], 80);
    {
        SessionLoadTimer always("resume", "s", clock, sink);
        now += std::chrono::milliseconds(1);
    }
    EXPECT_EQ(logged.size(), 2u);
}

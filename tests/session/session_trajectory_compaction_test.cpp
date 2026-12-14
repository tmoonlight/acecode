#include "session/session_trajectory.hpp"
#include "session/session_trajectory_compaction.hpp"
#include "session/session_trajectory_lines.hpp"
#include "session/session_trajectory_requests.hpp"
#include "session/session_writer_lease.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;
using Status = acecode::TrajectoryCompactionResult::Status;

namespace {

// 数据目录的最小样子:<root>/projects/<项目>/<会话>/trajectory.jsonl。
class TrajectoryCompactionTest : public ::testing::Test {
protected:
    void SetUp() override {
        root_ = fs::temp_directory_path() /
            fs::path("acecode-trajectory-compaction-" +
                     std::to_string(std::chrono::steady_clock::now()
                         .time_since_epoch().count()));
        project_ = root_ / "projects" / "0123456789abcdef";
        fs::create_directories(project_);
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(root_, ec);
    }

    std::string project_dir() const { return acecode::path_to_utf8(project_); }

    std::string path_of(const std::string& session_id) const {
        return acecode::SessionTrajectoryStorage::file_path(
            project_dir(), session_id);
    }

    // 旧版本写出来的文件:每条 model_request 带着到那一步为止的全部历史和工具表。
    // 每步新增一条 message_bytes 大小的消息,所以文件体积按步数的平方涨。
    void write_legacy(const std::string& session_id, int steps,
                      std::size_t message_bytes) {
        const std::string path = path_of(session_id);
        json history = json::array(
            {json{{"role", "system"}, {"content", std::string(2000, 's')}}});
        const json tools = json::array(
            {json{{"name", "probe"}, {"description", std::string(3000, 't')}}});
        std::uint64_t sequence = 0;
        for (int step = 1; step <= steps; ++step) {
            history.push_back(json{
                {"role", step % 2 ? "user" : "assistant"},
                {"content", "step " + std::to_string(step) + " " +
                                std::string(message_bytes, 'x')}});
            acecode::SessionTrajectoryRecord request;
            request.sequence = ++sequence;
            request.timestamp_ms = 1000 + static_cast<std::int64_t>(sequence);
            request.type = "model_request";
            request.payload = {{"step_index", step},
                               {"model", "probe-model"},
                               {"messages", history},
                               {"tools", tools}};
            ASSERT_TRUE(acecode::SessionTrajectoryStorage::append(path, request));
            acecode::SessionTrajectoryRecord response;
            response.sequence = ++sequence;
            response.timestamp_ms = 1000 + static_cast<std::int64_t>(sequence);
            response.type = "model_response";
            response.payload = {{"step_index", step}, {"content", "ok"}};
            ASSERT_TRUE(acecode::SessionTrajectoryStorage::append(path, response));
        }
    }

    static std::vector<json> logical_records(const std::string& path) {
        std::vector<json> records;
        for (const auto& record :
             acecode::SessionTrajectoryStorage::load_all(path)) {
            records.push_back(acecode::session_trajectory_record_to_json(record));
        }
        return records;
    }

    static std::uintmax_t size_of(const std::string& path) {
        return fs::file_size(acecode::path_from_utf8(path));
    }

    fs::path root_;
    fs::path project_;
};

// 触发场景:旧版本留下的轨迹文件,60 步、每步的请求都带全部历史(约 2.2 MB)。
// 期望:压缩后体积降到原来的十分之一以下,而读出来的每条记录(序号、时间、请求
// 的完整消息与工具表、其余记录)与压缩前逐条相同。
// 回归:用户磁盘被这类文件占满(单个 6.4 GB)。升级后必须把存量收回来,而且不能
// 丢内容 —— 这些记录是排查「当时到底发了什么」的唯一依据。
// 阈值:60 步时不重复的内容约 65 KB,旧文件约 2.2 MB,理论上能降到 5% 以下;
// 断言 10% 是留给每条记录固定开销的余量。
TEST_F(TrajectoryCompactionTest, LegacyFileShrinksWithoutLosingAnything) {
    write_legacy("session-a", 60, 1000);
    const std::string path = path_of("session-a");
    const auto before_size = size_of(path);
    const auto before = logical_records(path);
    ASSERT_EQ(before.size(), 120u);

    const auto result =
        acecode::compact_trajectory_file(project_dir(), "session-a");

    EXPECT_EQ(result.status, Status::Compacted);
    EXPECT_EQ(result.bytes_before, before_size);
    EXPECT_EQ(result.bytes_after, size_of(path));
    EXPECT_LT(size_of(path), before_size / 10);
    EXPECT_EQ(logical_records(path), before);
    EXPECT_FALSE(fs::exists(acecode::path_from_utf8(path + ".compact.tmp")));

    // 压过的文件再来一遍什么都不做。
    const auto again =
        acecode::compact_trajectory_file(project_dir(), "session-a");
    EXPECT_EQ(again.status, Status::AlreadyCompact);
}

// 触发场景:压缩时这个会话正被某个进程打开着(持有写入租约)。
// 期望:返回 Busy,文件一个字节都不动,临时文件清掉。
// 原因:正在写的会话随时会追加记录,换掉它的文件会丢掉刚写的那几条。
TEST_F(TrajectoryCompactionTest, SessionInUseIsLeftAlone) {
    write_legacy("session-b", 40, 1000);
    const std::string path = path_of("session-b");
    const auto before_size = size_of(path);

    acecode::WriterLease writer(project_dir(), "session-b");
    ASSERT_EQ(writer.acquire(project_dir(), "test").status,
              acecode::SessionWriterLeaseResult::Status::Acquired);

    const auto result =
        acecode::compact_trajectory_file(project_dir(), "session-b");

    EXPECT_EQ(result.status, Status::Busy);
    EXPECT_EQ(size_of(path), before_size);
    EXPECT_FALSE(fs::exists(acecode::path_from_utf8(path + ".compact.tmp")));
}

// 触发场景:重写进行到一半,别的进程往这个文件追加了一条记录(这里借「落盘前」的
// 回调来模拟:它在替换之前执行)。
// 期望:返回 Changed,原文件保留,新追加的记录还在。
// 原因:临时文件是按开始读取时的内容写的,这时替换就把后来追加的记录弄丢了。
TEST_F(TrajectoryCompactionTest, FileAppendedDuringRewriteIsNotReplaced) {
    write_legacy("session-c", 40, 1000);
    const std::string path = path_of("session-c");
    const auto before_size = size_of(path);

    const auto result = acecode::compact_trajectory_file(
        project_dir(), "session-c", {},
        [&path](const std::function<bool()>& commit) {
            acecode::SessionTrajectoryRecord late;
            late.sequence = 9999;
            late.timestamp_ms = 5000;
            late.type = "message";
            late.payload = {{"id", "late"}};
            EXPECT_TRUE(acecode::SessionTrajectoryStorage::append(path, late));
            return commit();
        });

    EXPECT_EQ(result.status, Status::Changed);
    EXPECT_GT(size_of(path), before_size);
    EXPECT_EQ(acecode::SessionTrajectoryStorage::last_sequence(path), 9999u);
}

// 触发场景:调用方不允许这时候改动数据目录(数据目录正在迁移),落盘回调直接
// 返回 false。
// 期望:文件不动,结果是 Busy(下次再试),不是失败。
TEST_F(TrajectoryCompactionTest, RefusedCommitLeavesTheFile) {
    write_legacy("session-d", 40, 1000);
    const std::string path = path_of("session-d");
    const auto before_size = size_of(path);

    const auto result = acecode::compact_trajectory_file(
        project_dir(), "session-d", {},
        [](const std::function<bool()>&) { return false; });

    EXPECT_EQ(result.status, Status::Busy);
    EXPECT_EQ(size_of(path), before_size);
}

// 触发场景:数据目录里有三个会话 —— 一个超过 1 MB 的旧格式文件、一个很小的旧
// 格式文件、一个超过 1 MB 但全是普通记录的文件。
// 期望:只有第一个被压缩;小文件不碰(省不下多少,不值得冒险);没有旧格式内容的
// 文件不碰。扫完后在 cache/trajectory-compaction.json 里记下处理过的文件,第二次
// 扫描不再重复处理。
// 阈值 1 MB 即 kTrajectoryCompactionMinBytes:本机 1.1 万个轨迹文件里绝大多数在
// 这以下,而体积几乎全在少数大文件上。
TEST_F(TrajectoryCompactionTest, SweepCompactsLargeLegacyFilesOnce) {
    write_legacy("big-legacy", 60, 1000);
    write_legacy("small-legacy", 5, 100);
    const std::string plain = path_of("big-plain");
    for (std::uint64_t sequence = 1; sequence <= 12; ++sequence) {
        acecode::SessionTrajectoryRecord record;
        record.sequence = sequence;
        record.timestamp_ms = 1000 + static_cast<std::int64_t>(sequence);
        record.type = "tool_end";
        record.payload = {{"output", std::string(100000, 'p')}};
        ASSERT_TRUE(acecode::SessionTrajectoryStorage::append(plain, record));
    }
    const auto legacy_before = logical_records(path_of("big-legacy"));
    const auto small_size = size_of(path_of("small-legacy"));
    const auto plain_size = size_of(plain);
    ASSERT_GT(size_of(path_of("big-legacy")),
              acecode::kTrajectoryCompactionMinBytes);
    ASSERT_GT(plain_size, acecode::kTrajectoryCompactionMinBytes);

    const auto first =
        acecode::sweep_trajectory_files(acecode::path_to_utf8(root_));

    EXPECT_FALSE(first.another_process_running);
    EXPECT_EQ(first.candidates, 2u);
    EXPECT_EQ(first.compacted, 1u);
    EXPECT_GT(first.bytes_reclaimed, 1000000u);
    EXPECT_EQ(logical_records(path_of("big-legacy")), legacy_before);
    EXPECT_EQ(size_of(path_of("small-legacy")), small_size);
    EXPECT_EQ(size_of(plain), plain_size);

    std::ifstream index_file(root_ / "cache" / "trajectory-compaction.json");
    ASSERT_TRUE(index_file.is_open());
    const auto index = json::parse(index_file);
    EXPECT_TRUE(index["files"].contains("0123456789abcdef/big-plain"));

    const auto second =
        acecode::sweep_trajectory_files(acecode::path_to_utf8(root_));
    EXPECT_EQ(second.compacted, 0u);
}

// 两个文件逐条比较「读出来的内容」:请求还原成全量后比,其余记录直接比。一次只
// 在内存里放一条记录,几百 MB 的真实文件也能比。返回比过的记录数,-1 表示不一致。
long long compare_logical_content(const std::string& left_path,
                                  const std::string& right_path) {
    acecode::TrajectoryLineReader left(left_path);
    acecode::TrajectoryLineReader right(right_path);
    if (!left.valid() || !right.valid()) return -1;
    acecode::TrajectoryRequestHydrator left_requests;
    acecode::TrajectoryRequestHydrator right_requests;
    const auto next = [](acecode::TrajectoryLineReader& input,
                         acecode::TrajectoryRequestHydrator& requests,
                         json* value) {
        std::string line;
        bool terminated = true;
        if (!input.next(line, &terminated)) return false;
        const auto parsed = json::parse(line, nullptr, false);
        acecode::SessionTrajectoryRecord record;
        if (!parsed.is_discarded() &&
            acecode::session_trajectory_record_from_json(parsed, &record)) {
            if (acecode::TrajectoryRequestHydrator::is_request(record)) {
                requests.consume(record);
                record.payload = acecode::TrajectoryRequestHydrator::hydrate(
                    std::move(record.payload), requests.current());
            }
            *value = acecode::session_trajectory_record_to_json(record);
        } else {
            *value = line;  // 坏行必须原样保留
        }
        return true;
    };
    long long compared = 0;
    for (;;) {
        json left_value;
        json right_value;
        const bool has_left = next(left, left_requests, &left_value);
        const bool has_right = next(right, right_requests, &right_value);
        if (has_left != has_right) return -1;
        if (!has_left) return compared;
        if (left_value != right_value) return -1;
        ++compared;
    }
}

// 触发场景:拿一批真实的轨迹文件(从用户数据目录复制出来的副本)做批量验证。
// 设 ACECODE_TRAJECTORY_SAMPLE_DIR 指向放这些副本的目录才运行;平时跳过。
// 期望:每个文件压缩后,读出来的内容与原文件逐条相同;输出每个文件的前后体积。
// 合成数据只覆盖想得到的形状;真实会话里有图片、压缩、换模型、恢复、坏行,体积
// 能不能降下来、内容会不会走样,要用真实文件说话。测试只读样本目录,不改它。
TEST_F(TrajectoryCompactionTest, RealSamplesKeepTheirContent) {
    const char* sample_dir = std::getenv("ACECODE_TRAJECTORY_SAMPLE_DIR");
    if (!sample_dir || !*sample_dir) {
        GTEST_SKIP() << "set ACECODE_TRAJECTORY_SAMPLE_DIR to run";
    }
    std::size_t index = 0;
    for (const auto& sample : fs::directory_iterator(fs::u8path(sample_dir))) {
        if (!sample.is_regular_file()) continue;
        const std::string session_id = "sample-" + std::to_string(++index);
        const std::string path = path_of(session_id);
        fs::create_directories(acecode::path_from_utf8(path).parent_path());
        fs::copy_file(sample.path(), acecode::path_from_utf8(path));
        SCOPED_TRACE(acecode::path_to_utf8(sample.path().filename()));

        const auto started = std::chrono::steady_clock::now();
        const auto result =
            acecode::compact_trajectory_file(project_dir(), session_id);
        const auto seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started).count();
        const auto records = compare_logical_content(
            acecode::path_to_utf8(sample.path()), path);
        EXPECT_GE(records, 0) << "content differs after compaction";
        std::cout << "[sample] " << acecode::path_to_utf8(sample.path().filename())
                  << " status=" << static_cast<int>(result.status)
                  << " records=" << records
                  << " bytes " << result.bytes_before << " -> "
                  << size_of(path) << " in " << seconds << "s\n";
        std::error_code ec;
        fs::remove(acecode::path_from_utf8(path), ec);
    }
    EXPECT_GT(index, 0u) << "no sample files found";
}

// 触发场景:要求停止(daemon 正在退出)。
// 期望:马上返回 Stopped,不留临时文件,原文件不动;下次启动再接着做。
TEST_F(TrajectoryCompactionTest, StopRequestAbortsCleanly) {
    write_legacy("session-e", 40, 1000);
    const std::string path = path_of("session-e");
    const auto before_size = size_of(path);

    const auto result = acecode::compact_trajectory_file(
        project_dir(), "session-e", [] { return true; });

    EXPECT_EQ(result.status, Status::Stopped);
    EXPECT_EQ(size_of(path), before_size);
    EXPECT_FALSE(fs::exists(acecode::path_from_utf8(path + ".compact.tmp")));
}

} // namespace

#pragma once

#include "session_trajectory.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// 轨迹文件的两种读法,都是一遍流式扫描,内存只跟返回的内容成正比:
//   - load_trajectory_window:轨迹页面要的一页记录;
//   - load_hydrated_trajectory_tail:反馈包要的「最近几次请求的原文」。
// model_request 在文件里是增量形式(session_trajectory_requests.hpp),两者都
// 在这里还原,调用方看到的仍是旧格式。
namespace acecode {

// 超过这个大小的文件不扫:只会是还没被后台压缩的旧格式文件,页面轮询时每次
// 解析几个 GB 会一直占满一个核。压缩完成后自然恢复。
constexpr std::uint64_t kSessionTrajectoryMaxScanBytes = 512ull * 1024 * 1024;

struct SessionTrajectoryWindowQuery {
    // tail:取最后 limit 条(有 before 时取 sequence < before 的最后 limit 条);
    // 否则取 sequence > after 的前 limit 条。
    bool tail = false;
    bool has_before = false;
    std::uint64_t before = 0;
    std::uint64_t after = 0;
    std::size_t limit = kSessionTrajectoryDefaultPageSize;
};

struct SessionTrajectoryWindow {
    // model_request 的 messages 只含 system / developer 消息,tools 是完整工具表。
    std::vector<SessionTrajectoryRecord> records;
    bool has_more = false;
    bool has_older = false;
    bool any_record = false;
    bool skipped_oversize = false;
    std::uint64_t latest_sequence = 0;
    SessionTrajectoryLoadDiagnostics diagnostics;
};

// observer 对文件里每条有效记录调用一次(页内页外都调),记录的 model_request
// 内容还没还原;只用来收集 id 之类的轻量信息。
using SessionTrajectoryObserver =
    std::function<void(const SessionTrajectoryRecord&)>;

SessionTrajectoryWindow load_trajectory_window(
    const std::string& path,
    const SessionTrajectoryWindowQuery& query,
    const SessionTrajectoryObserver& observer = {});

struct HydratedTrajectoryTail {
    // model_request 行换成带全量 messages / tools 的旧格式,其余各行原样保留。
    std::string text;
    std::uint64_t file_bytes = 0;
    bool available = false;
    bool truncated = false;
};

// 取文件尾部、还原后不超过 max_bytes 的那些记录。最新一条记录自己就超限时,
// 保留它的尾部残行,好过什么都不给。
HydratedTrajectoryTail load_hydrated_trajectory_tail(const std::string& path,
                                                     std::size_t max_bytes);

} // namespace acecode

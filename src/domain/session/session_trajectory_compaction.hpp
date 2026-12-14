#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

// 存量轨迹文件的压缩。旧版本每次模型请求都把整份历史写一遍,单个会话的
// trajectory.jsonl 能到几个 GB。这里把旧格式的 model_request 重写成增量形式
// (session_trajectory_requests.hpp),内容一条不丢,其余记录原样保留。
namespace acecode {

// 小于这个大小的文件不值得处理。
constexpr std::uint64_t kTrajectoryCompactionMinBytes = 1024 * 1024;

struct TrajectoryCompactionResult {
    enum class Status {
        Compacted,       // 已换成压缩后的文件
        AlreadyCompact,  // 没有旧格式内容,或压不下多少
        Busy,            // 会话正被某个进程使用,下次再说
        Changed,         // 处理期间文件被改过,下次再说
        Failed,          // 读写出错(磁盘满、文件被占用等),下次再说
        Stopped,         // 调用方要求停止
    };
    Status status = Status::Failed;
    std::uint64_t bytes_before = 0;
    std::uint64_t bytes_after = 0;
};

using TrajectoryStopCheck = std::function<bool()>;
// 真正改动数据目录的那一步(替换文件、写索引)交给它执行:它可以先拿到自己的
// 许可再调用 commit,拿不到就返回 false,这一步留到下次。commit 在调用期间同步
// 执行,不会被保存。不传则直接执行。
using TrajectoryCommitGuard =
    std::function<bool(const std::function<bool()>& commit)>;

// 压缩一个会话的轨迹文件。耗时的重写写到同目录的临时文件,不占会话;只在最后
// 替换的一瞬间独占会话,并确认文件自开始读取以来没变过。
TrajectoryCompactionResult compact_trajectory_file(
    const std::string& project_dir,
    const std::string& session_id,
    const TrajectoryStopCheck& should_stop = {},
    const TrajectoryCommitGuard& guard = {});

struct TrajectorySweepSummary {
    bool another_process_running = false;
    std::size_t candidates = 0;
    std::size_t compacted = 0;
    std::uint64_t bytes_reclaimed = 0;
};

// 扫一遍 <data_dir>/projects/*/*/trajectory.jsonl,从大到小逐个压缩。同一个数据
// 目录同一时刻只有一个进程在扫;处理过且之后没再变的文件记在
// <data_dir>/cache/trajectory-compaction.json 里,下次直接跳过。
TrajectorySweepSummary sweep_trajectory_files(
    const std::string& data_dir,
    const TrajectoryStopCheck& should_stop = {},
    const TrajectoryCommitGuard& guard = {});

} // namespace acecode

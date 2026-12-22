#pragma once

#include "loop_types.hpp"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace acecode {
class SessionRegistry;
class SessionClient;
}

namespace acecode::loop {

enum class SessionCleanupMode { Off, Archive, Delete };

SessionCleanupMode session_cleanup_mode(const LoopDefinition& loop);

// 按运行先后从新到旧逐个喂入会话的状态,回答这个会话该不该清理。visible = 侧栏里
// 看得到:存在、未归档、未置顶。前 keep 个可见会话保留(在跑的也占一个名额),之后
// 可见且不在跑的才清理;不可见的不计数也不动。
class OldSessionSelector {
public:
    explicit OldSessionSelector(int keep) : remaining_(keep) {}
    bool is_old(bool visible, bool busy);

private:
    int remaining_;
};

// 执行会话 meta 的存放位置。工作区任务的会话都在工作区项目目录(进 worktree
// 不改存储位置);无工作区任务每个会话有自己的缓存目录,置顶清单在缓存根。
struct LoopSessionStorage {
    std::string id;
    std::string project_dir;
    std::filesystem::path pinned_sessions_path;
    // 位置可信:在这里找不到会话文件,就是真的已经删掉了。工作区目录现在连不上、
    // 或查找途中出错时为 false。
    bool certain = false;
};

// 逐个算出会话的存放位置。同一个工作目录只算一次;没记工作目录的老记录在默认位置
// 找不到时,才把所有项目目录的文件名扫一遍,一个实例最多扫一次。
class LoopSessionLocator {
public:
    LoopSessionLocator(const LoopDefinition& loop, std::vector<LoopRunSession> runs,
                       const std::string& no_workspace_cache_root);

    std::size_t size() const { return runs_.size(); }
    const LoopRunSession& run(std::size_t index) const { return runs_[index]; }
    LoopSessionStorage locate(std::size_t index);

private:
    LoopSessionStorage default_location(const LoopRunSession& run);
    void scan_projects_for_legacy_runs();

    std::string loop_id_;
    std::string loop_cwd_;
    std::string root_;
    std::vector<LoopRunSession> runs_;
    std::unordered_map<std::string, LoopSessionStorage> by_cwd_; // id 留空
    std::unordered_map<std::string, LoopSessionStorage> legacy_;
    bool legacy_scanned_ = false;
    bool legacy_scan_complete_ = false;
};

std::vector<LoopSessionStorage> loop_session_storage(const LoopDefinition& loop,
    const std::vector<LoopRunSession>& runs, const std::string& no_workspace_cache_root);

struct LoopSessionCleanupResult {
    std::vector<std::string> archived;
    std::vector<std::string> deleted;
};

// 按 loop 的开关处理一个任务的执行会话,从新到旧逐个 visit:超出 keep_recent_sessions
// 的旧会话归档,或连同子会话永久删除。
class LoopSessionCleaner {
public:
    LoopSessionCleaner(LoopDefinition loop, SessionRegistry& registry, SessionClient& client);

    // 返回 true = 这个会话处理完了,以后不必再看(刚归档 / 刚删除 / 早就归档或已经不在)。
    bool visit(const LoopSessionStorage& storage);
    const LoopSessionCleanupResult& result() const { return result_; }

private:
    LoopDefinition loop_;
    SessionCleanupMode mode_;
    SessionRegistry& registry_;
    SessionClient& client_;
    OldSessionSelector selector_;
    std::map<std::filesystem::path, std::set<std::string>> pins_by_scope_;
    LoopSessionCleanupResult result_;
};

// 只处理传进来的这些会话,一次做完。开关都关时什么都不做。
LoopSessionCleanupResult cleanup_old_loop_sessions(
    const LoopDefinition& loop,
    const std::vector<LoopSessionStorage>& sessions,
    SessionRegistry& registry,
    SessionClient& client);

// 一个任务的一次清理,分多段做:跑过几千次的任务第一次清理要读几千个文件,调度线程
// 只在没有到点任务时做一小段,做完一段就回去看有没有任务要启动。
class LoopSessionCleanupJob {
public:
    LoopSessionCleanupJob(const LoopDefinition& loop, std::vector<LoopRunSession> runs,
                          SessionRegistry& registry, SessionClient& client);

    // 做到 deadline 为止,至少处理一个会话。返回 true = 全部做完。
    bool step(std::chrono::steady_clock::time_point deadline);
    // 取走这段时间里处理完的运行 id(交给 LoopStore::settle_run_sessions)。
    std::vector<std::string> take_settled_runs();

private:
    LoopSessionLocator locator_;
    LoopSessionCleaner cleaner_;
    std::size_t next_ = 0;
    std::vector<std::string> settled_runs_;
};

} // namespace acecode::loop

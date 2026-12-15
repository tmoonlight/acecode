#pragma once

#include "platform/unique_sqlite.hpp"

#include "loop_schedule.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace acecode::loop {

struct StoreError {
    std::string code;
    std::string message;
};

enum class ClaimDisposition { None, Claimed };

struct ClaimResult {
    ClaimDisposition disposition = ClaimDisposition::None;
    std::optional<LoopDefinition> loop;
    std::optional<LoopRun> run;
};

class LoopStore {
public:
    explicit LoopStore(std::filesystem::path database_path);
    ~LoopStore();

    LoopStore(const LoopStore&) = delete;
    LoopStore& operator=(const LoopStore&) = delete;

    static std::filesystem::path default_database_path();

    bool initialize(StoreError* error = nullptr);
    bool available() const;

    std::vector<LoopDefinition> list_loops(StoreError* error = nullptr) const;
    std::optional<LoopDefinition> get_loop(const std::string& id,
                                           StoreError* error = nullptr) const;
    std::optional<LoopDefinition> create_loop(LoopDefinition value,
                                              std::int64_t now_ms,
                                              StoreError* error = nullptr);
    std::optional<LoopDefinition> update_loop(const std::string& id,
                                              LoopDefinition value,
                                              std::int64_t now_ms,
                                              StoreError* error = nullptr);
    std::optional<LoopDefinition> set_loop_enabled(const std::string& id,
                                                   bool enabled,
                                                   std::int64_t now_ms,
                                                   StoreError* error = nullptr);
    bool delete_loop(const std::string& id, StoreError* error = nullptr);

    std::vector<LoopRun> list_runs(const std::string& loop_id,
                                   int limit = 100,
                                   StoreError* error = nullptr) const;
    // 这个任务全部运行记录里的会话 id,按计划时间从新到旧去重;不受 list_runs
    // 的条数上限约束,旧会话清理靠它找到最早的那些。
    // 按运行 id 取记录(侧栏给定时任务的会话行标红用);找不到的 id 不出现在结果里。
    std::map<std::string, LoopRun> get_runs(const std::vector<std::string>& run_ids,
                                            StoreError* error = nullptr) const;
    std::vector<LoopRunSession> list_run_sessions(const std::string& loop_id,
                                                  StoreError* error = nullptr) const;
    std::optional<std::int64_t> earliest_next_run_at(StoreError* error = nullptr) const;

    // Called once at scheduler startup/wake reconciliation. Past occurrences
    // are aggregated as missed and never returned for execution.
    bool record_offline_missed(std::int64_t now_ms,
                               const std::string& owner_id,
                               StoreError* error = nullptr);

    // Claims at most one due occurrence and advances the definition's
    // next_run_at in the same transaction. Active runs of this LOOP or of other
    // LOOPs in the same workspace do not block it: runs may overlap.
    ClaimResult claim_due(std::int64_t now_ms,
                          const std::string& owner_id,
                          StoreError* error = nullptr);

    // Reserves a manual execution without changing the definition or schedule.
    ClaimResult claim_now(const std::string& id, std::int64_t now_ms,
                          const std::string& owner_id, StoreError* error = nullptr);

    bool update_run_state(const std::string& run_id,
                          RunStatus status,
                          std::int64_t now_ms,
                          const std::string& reason = {},
                          const std::string& session_id = {},
                          const std::string& worktree_path = {},
                          const std::string& worktree_branch = {},
                          StoreError* error = nullptr);

    // 记录运行结束时主 checkout 里新出现的改动路径(写边界事后检测结果)。
    bool set_run_workspace_touched(const std::string& run_id,
                                   const std::vector<std::string>& paths,
                                   StoreError* error = nullptr);

    // 运行中看到会话事件时刷新最后活动时间;已结束的运行不动。
    bool touch_run_activity(const std::string& run_id,
                            std::int64_t now_ms,
                            StoreError* error = nullptr);

    bool interrupt_owner_runs(const std::string& owner_id,
                              std::int64_t now_ms,
                              StoreError* error = nullptr);

private:
    bool ensure_available(StoreError* error) const;
    std::vector<LoopDefinition> list_loops_locked(StoreError* error) const;
    std::optional<LoopDefinition> get_loop_locked(const std::string& id,
                                                  StoreError* error) const;
    bool begin_locked(StoreError* error) const;
    bool commit_locked(StoreError* error) const;
    void rollback_locked() const;

    std::filesystem::path db_path_;
    platform::UniqueSqlite db_;
    mutable std::mutex mu_;
};

} // namespace acecode::loop

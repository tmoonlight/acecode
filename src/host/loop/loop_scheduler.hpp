#pragma once

#include "loop_store.hpp"

#include "session/session_client.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include "utils/joining_thread.hpp"
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace acecode {
class SessionRegistry;
struct AppConfig;
}

namespace acecode::loop {

std::string build_loop_system_context(const LoopDefinition& loop,
                                      const LoopRun& run,
                                      const std::string& execution_root,
                                      const std::string& worktree_branch);
bool should_create_loop_worktree(const LoopDefinition& loop, bool git_workspace);

// 写边界的事后检测:与 launch 时记下的主 checkout `git status` 基线比对,
// 返回运行期间新出现的改动路径。工具层守卫只认参数里的路径和命令里看得见
// 的写目标,`cd 主仓 && node fix.js` 这类动态写入只能靠它事后发现。git 不
// 可用 / 非仓库返回空(当作不可知,不当作没改)。
std::vector<std::string> detect_workspace_touched(const std::string& workspace_cwd,
                                                  const std::vector<std::string>& baseline);

struct LoopEventState {
    bool waiting_user = false;
    std::string error;
    // 回合里最近一条 error 角色消息的第一行(模型请求失败等),回合以 error 结束时当失败原因。
    std::string turn_error;
    // 还没答复的确认 / 提问(按 request_id);没带 id 的等待记在 unkeyed_wait 里。
    std::unordered_set<std::string> pending_requests;
    bool unkeyed_wait = false;
    // 上一次写入「最后活动时间」的时刻,按 kLoopRunActivityWriteMs 节流。
    std::int64_t last_activity_write_ms = 0;
};

// Applies one session event to a LOOP run. The returned status is persisted by
// LoopScheduler; nullopt means the event does not change the durable run state.
std::optional<RunStatus> apply_loop_session_event(const SessionEvent& event,
                                                  LoopEventState& state,
                                                  std::string& reason);

// 这条事件要不要写一次最后活动时间:距上次写入满 kLoopRunActivityWriteMs 才写,写了就记下时刻。
// 回放的旧事件不算活动。
bool loop_run_activity_due(const SessionEvent& event, LoopEventState& state, std::int64_t now_ms);

class LoopScheduler {
public:
    using Clock = std::function<std::int64_t()>;

    LoopScheduler(LoopStore& store,
                  SessionRegistry& registry,
                  SessionClient& client,
                  const AppConfig& config,
                  Clock clock = {});
    ~LoopScheduler();

    LoopScheduler(const LoopScheduler&) = delete;
    LoopScheduler& operator=(const LoopScheduler&) = delete;

    bool start(StoreError* error = nullptr);
    void stop();
    void notify_changed();
    std::optional<LoopRun> run_now(const std::string& id, StoreError* error = nullptr);
    bool running() const { return running_.load(); }

private:
    struct CallbackState;

    void run();
    void launch(const LoopDefinition& loop, const LoopRun& run, bool manual = false);
    // 新一轮的会话出现后,按任务开关把更早的执行会话归档或删除到只剩最近几个。
    void cleanup_old_sessions(const LoopDefinition& loop);
    bool model_exists(const std::string& name) const;
    void fail_run(const LoopDefinition& loop,
                  const LoopRun& run,
                  const std::string& reason,
                  bool disable_loop = false,
                  const std::string& session_id = {});

    LoopStore& store_;
    SessionRegistry& registry_;
    SessionClient& client_;
    const AppConfig& config_;
    Clock clock_;
    std::string owner_id_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::mutex wait_mu_;
    std::condition_variable wait_cv_;
    std::uint64_t change_generation_ = 0; // guarded by wait_mu_
    std::deque<ClaimResult> pending_runs_; // owned snapshots, guarded by wait_mu_
    std::shared_ptr<CallbackState> callbacks_; // Shared with session listeners until stop unsubscribes.
    acecode::JoiningThread worker_;
};

} // namespace acecode::loop

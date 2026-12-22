#pragma once

#include "loop_session_cleanup.hpp"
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

// 调度线程单次最多等这么久,醒来按墙上时钟重新核对。不能一次等到下次到点:
// 电脑休眠的时间不计入等待(Windows 8 起的等待超时、Linux 的单调时钟都是这样),
// 夜里合盖的笔记本会晚醒几个小时,第二天到点的任务就被记成错过;别的 daemon
// 直接写库的新任务也要靠这次核对才看得到。
constexpr std::int64_t kLoopSchedulerPollMs = 15'000;
// 到点后这么久之内被调度线程看到的仍照常运行,更早的记为错过(离线期间到点)。
// 要大于轮询上限(休眠醒来最多晚一个轮询周期才看到),也要小于最短间隔 1 分钟
// (否则晚醒的每分钟任务会一口气补跑两次)。
constexpr std::int64_t kLoopLiveWakeGraceMs = 45'000;
static_assert(kLoopLiveWakeGraceMs > kLoopSchedulerPollMs &&
              kLoopLiveWakeGraceMs < kLoopMinuteMs);
// 跑完的会话每隔这么久看一次,连续两次之间没有任何动静、也没有页面在看,就移出内存(每个
// 会话占一个线程和几百 KB)。所以最快跑完两分钟后释放;再打开时从记录恢复。
constexpr std::int64_t kFinishedSessionCheckMs = kLoopMinuteMs;
// 登录账号带来的模型随桌面页面第一次同步才发布进配置(见 register_desktop_account),
// daemon 刚起来时还没有。调度器启动后这么久之内,账号模型任务先等它出现再判断。
constexpr std::int64_t kAccountModelStartupWaitMs = 90'000;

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
                  Clock clock = {},
                  std::int64_t poll_ms = kLoopSchedulerPollMs);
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
    // 新一轮的会话出现后,登记这个任务要清理旧会话(按开关归档或删除到只剩最近几个)。
    void queue_old_session_cleanup(const LoopDefinition& loop);
    // 调度线程没有任务要启动时做一小段清理;没有要清理的返回 false。
    bool cleanup_old_sessions_step();
    // 把跑完一阵、没人在用的会话移出内存。同样一次做一小段,返回 true 表示还没做完。
    bool release_finished_sessions_step();
    bool model_exists(const std::string& name);
    // 账号模型在启动等待期内反复核对,出现就返回 true;等不到或调度器停止返回 false。
    bool wait_for_account_model(const std::string& name);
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
    std::int64_t poll_ms_;
    std::atomic<std::int64_t> started_at_ms_{0};
    std::string owner_id_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::mutex wait_mu_;
    std::condition_variable wait_cv_;
    std::uint64_t change_generation_ = 0; // guarded by wait_mu_
    std::deque<ClaimResult> pending_runs_; // owned snapshots, guarded by wait_mu_
    std::deque<std::string> cleanup_queue_;             // 任务 id;只在调度线程上用
    std::unique_ptr<LoopSessionCleanupJob> cleanup_job_; // 同上
    struct FinishedSession {
        std::string id;
        std::int64_t check_at_ms = 0;
        std::uint64_t last_seq = 0; // 上次查看时的事件序号,没变说明这段时间没人动过它
    };
    std::deque<FinishedSession> finished_sessions_; // 按查看时间排;只在调度线程上用
    std::shared_ptr<CallbackState> callbacks_; // Shared with session listeners until stop unsubscribes.
    acecode::JoiningThread worker_;
};

} // namespace acecode::loop

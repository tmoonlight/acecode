#include "utils/joining_thread.hpp"
#include "loop_scheduler.hpp"

#include "config/config.hpp"
#include "loop_request.hpp"
#include "loop_session_cleanup.hpp"
#include "session_host/session_registry.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"
#include "utils/uuid.hpp"
#include "worktree/worktree_core.hpp"
#include "worktree/worktree_manager.hpp"

#include <algorithm>
#include <filesystem>
#include <sstream>
#include <utility>
#include <vector>

namespace acecode::loop {
namespace {

std::int64_t system_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string event_error(const SessionEvent& event) {
    if (!event.payload.is_object()) return "session_error";
    for (const char* key : {"reason", "error", "message"}) {
        auto it = event.payload.find(key);
        if (it != event.payload.end() && it->is_string() && !it->get<std::string>().empty()) {
            return it->get<std::string>();
        }
    }
    return "session_error";
}

// 错误消息形如「[Error] HTTP 400 from openai model x\n{...}」:只留第一行,去掉前缀,截短。
std::string turn_error_reason(const std::string& content) {
    std::string line = content.substr(0, content.find('\n'));
    constexpr const char* kPrefix = "[Error] ";
    if (line.rfind(kPrefix, 0) == 0) line.erase(0, std::char_traits<char>::length(kPrefix));
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    return truncate_utf8_prefix(line, 240);
}

} // namespace

struct LoopScheduler::CallbackState {
    std::mutex mu;
    bool active = true;
    LoopStore* store = nullptr;
    SessionClient* client = nullptr;
    LoopScheduler::Clock clock;
    std::unordered_map<std::string, SessionClient::SubscriptionId> subscriptions;
    std::unordered_map<std::string, LoopEventState> events;
    std::vector<std::string> finished_sessions; // 刚跑完、还没排进释放队列的会话。
};

std::string build_loop_system_context(const LoopDefinition& loop,
                                      const LoopRun& run,
                                      const std::string& execution_root,
                                      const std::string& worktree_branch) {
    std::ostringstream out;
    out << "You are executing daemon-owned LOOP '" << loop.name << "' (loop_id="
        << loop.id << ", run_id=" << run.id << ").\n"
        << "Complete the coding task autonomously inside the execution root: "
        << (execution_root.empty() ? "the daemon no-workspace root" : execution_root) << ".\n"
        << "This run is one execution of the scheduled task; ACECode's scheduler already "
           "handles timing. Do the task once now. If the task text asks to create a scheduled "
           "task or describes a schedule (for example \"建立定时任务，每天…\"), that is the "
           "original creation wording: perform the underlying work and do not create or "
           "schedule tasks.\n";
    if (loop.permission_mode == "yolo") {
        out << "This LOOP uses Yolo mode. Read access outside the execution root is allowed, "
               "but every write must remain inside the execution root. AskUserQuestion is "
               "answered automatically; choose the best option and continue.\n";
    } else {
        out << "This LOOP uses Default mode. Permission requests and AskUserQuestion must wait "
               "for the user exactly as in an ordinary Default session.\n";
    }
    if (!worktree_branch.empty()) {
        out << "You are working in isolated Git worktree branch '" << worktree_branch << "'. "
               "Do not merge, rebase, push, or remove the worktree. When finished, summarize "
               "the changes and ask in your normal final assistant message whether the user "
               "wants to merge them into the main branch. Do not use AskUserQuestion for the "
               "merge decision.\n";
    }
    out << "Do not bypass the write boundary through shell scripts, child processes, symlinks, "
           "or indirect tools.";
    return out.str();
}

bool should_create_loop_worktree(const LoopDefinition& loop, bool git_workspace) {
    return loop.use_worktree && !loop.workspace_cwd.empty() && git_workspace;
}

std::vector<std::string> detect_workspace_touched(const std::string& workspace_cwd,
                                                  const std::vector<std::string>& baseline) {
    auto after = worktree::list_status_lines(workspace_cwd);
    if (!after) return {};
    return worktree::newly_changed_paths(baseline, *after);
}

std::optional<RunStatus> apply_loop_session_event(const SessionEvent& event,
                                                  LoopEventState& state,
                                                  std::string& reason) {
    reason.clear();
    const auto request_id = [&event] {
        return event.payload.is_object() ? event.payload.value("request_id", std::string{})
                                         : std::string{};
    };
    const auto clear_waiting = [&state] {
        state.pending_requests.clear();
        state.unkeyed_wait = false;
        state.waiting_user = false;
    };
    if (event.kind == SessionEventKind::PermissionRequest ||
        event.kind == SessionEventKind::QuestionRequest) {
        const auto id = request_id();
        if (id.empty()) state.unkeyed_wait = true;
        else state.pending_requests.insert(id);
        state.waiting_user = true;
        return RunStatus::WaitingUser;
    }
    if (event.kind == SessionEventKind::AgentProgress && event.payload.is_object() &&
        event.payload.value("phase", std::string{}) == "permission_waiting") {
        state.unkeyed_wait = true;
        state.waiting_user = true;
        return RunStatus::WaitingUser;
    }
    // 确认 / 提问答复(或超时、取消)后回合接着跑,忙碌状态不会再翻转一次,只能在这里改回执行中;
    // 否则记录一直停在「等待用户」,页面会把正常在跑的任务标成要处理。
    if (event.kind == SessionEventKind::PermissionClosed ||
        event.kind == SessionEventKind::QuestionClosed) {
        state.pending_requests.erase(request_id());
        state.unkeyed_wait = false;
        if (!state.waiting_user || !state.pending_requests.empty()) return std::nullopt;
        state.waiting_user = false;
        return RunStatus::Running;
    }
    if (event.kind == SessionEventKind::BusyChanged && event.payload.is_object() &&
        event.payload.value("busy", false) && state.waiting_user) {
        clear_waiting();
        return RunStatus::Running;
    }
    if (event.kind == SessionEventKind::Error) {
        state.error = event_error(event);
        return std::nullopt;
    }
    if (event.kind == SessionEventKind::Message && event.payload.is_object() &&
        event.payload.value("role", std::string{}) == "error") {
        state.turn_error = turn_error_reason(event.payload.value("content", std::string{}));
        return std::nullopt;
    }
    if (event.kind == SessionEventKind::Done) {
        if (!state.error.empty()) {
            reason = state.error;
            return RunStatus::Failed;
        }
        // 模型请求失败、压缩失败、到达轮数上限都不发 Error 事件,只在 Done 里给 outcome=error;
        // 以前只认 Error 事件,这些运行都被记成「已完成」。
        if (event.payload.is_object() && event.payload.value("outcome", std::string{}) == "error") {
            reason = state.turn_error.empty() ? std::string("turn_error") : state.turn_error;
            return RunStatus::Failed;
        }
        return RunStatus::Completed;
    }
    return std::nullopt;
}

bool loop_run_activity_due(const SessionEvent& event, LoopEventState& state, std::int64_t now_ms) {
    if (event.replayed) return false;
    if (state.last_activity_write_ms != 0 &&
        now_ms - state.last_activity_write_ms < kLoopRunActivityWriteMs) {
        return false;
    }
    state.last_activity_write_ms = now_ms;
    return true;
}

LoopScheduler::LoopScheduler(LoopStore& store,
                             SessionRegistry& registry,
                             SessionClient& client,
                             const AppConfig& config,
                             Clock clock,
                             std::int64_t poll_ms)
    : store_(store), registry_(registry), client_(client), config_(config),
      clock_(clock ? std::move(clock) : Clock(system_now_ms)),
      poll_ms_(std::clamp<std::int64_t>(poll_ms, 1, kLoopSchedulerPollMs)),
      owner_id_(generate_uuid()), callbacks_(std::make_shared<CallbackState>()) {
    callbacks_->store = &store_;
    callbacks_->client = &client_;
    callbacks_->clock = clock_;
}

LoopScheduler::~LoopScheduler() { stop(); }

bool LoopScheduler::start(StoreError* error) {
    if (running_.exchange(true)) return true;
    stop_requested_.store(false);
    {
        std::lock_guard<std::mutex> lock(callbacks_->mu);
        callbacks_->active = true;
    }
    // 刚过点不久的(升级重启、开另一个工作区新起 daemon、刚开机)照常运行,与调度
    // 循环同一个宽限;以前这里零宽限,别的 daemon 正要领的任务会被新起的 daemon 记成错过。
    // 记录失败不致命:调度循环每一圈都会重试,以前失败一次整个进程都不再调度。
    started_at_ms_.store(clock_());
    StoreError missed_error;
    if (!store_.record_offline_missed(clock_() - kLoopLiveWakeGraceMs, owner_id_, &missed_error)) {
        LOG_WARN("[loop] startup missed-run check failed: " + missed_error.message);
        if (error) *error = missed_error;
    }
    worker_ = acecode::JoiningThread([this] { run(); });
    return true;
}

void LoopScheduler::stop() {
    {
        std::lock_guard<std::mutex> lock(wait_mu_);
        if (!running_.exchange(false)) return;
        stop_requested_.store(true);
    }
    wait_cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    cleanup_queue_.clear();
    cleanup_job_.reset();
    finished_sessions_.clear();
    {
        std::lock_guard<std::mutex> lock(wait_mu_);
        pending_runs_.clear();
    }

    std::vector<std::pair<std::string, SessionClient::SubscriptionId>> subscriptions;
    {
        std::lock_guard<std::mutex> lock(callbacks_->mu);
        callbacks_->active = false;
        for (const auto& item : callbacks_->subscriptions) subscriptions.push_back(item);
        callbacks_->subscriptions.clear();
        callbacks_->events.clear();
        callbacks_->finished_sessions.clear();
    }
    for (const auto& [session_id, id] : subscriptions) {
        client_.unsubscribe(session_id, id);
        client_.abort(session_id);
    }
    StoreError ignored;
    store_.interrupt_owner_runs(owner_id_, clock_(), &ignored);
}

void LoopScheduler::notify_changed() {
    {
        std::lock_guard<std::mutex> lock(wait_mu_);
        ++change_generation_;
    }
    wait_cv_.notify_all();
}

std::optional<LoopRun> LoopScheduler::run_now(const std::string& id, StoreError* error) {
    std::unique_lock<std::mutex> lock(wait_mu_);
    if (!running_.load() || stop_requested_.load()) {
        if (error) *error = {"LOOP_UNAVAILABLE", "Task scheduler is not running"};
        return std::nullopt;
    }
    auto claim = store_.claim_now(id, clock_(), owner_id_, error);
    if (claim.disposition != ClaimDisposition::Claimed) return std::nullopt;
    auto run = claim.run;
    pending_runs_.push_back(std::move(claim));
    lock.unlock();
    wait_cv_.notify_all();
    return run;
}

bool LoopScheduler::model_exists(const std::string& name) {
    // 每个工作区一个 daemon,都在抢同一个任务库。先读入 config.json 的改动,再按新建会话
    // 同一份模型表判断;以前只看本进程内存里的旧列表,另一个工作区刚加的模型会被领到任务
    // 的 daemon 判成「模型不可用」并把任务停用。没接配置时(测试)退回本地列表。
    if (const auto available = registry_.has_model_profile(name)) return *available;
    for (const auto& model : config_.saved_models) {
        if (model.name == name) return true;
    }
    return false;
}

bool LoopScheduler::wait_for_account_model(const std::string& name) {
    const auto give_up_at = started_at_ms_.load() + kAccountModelStartupWaitMs;
    const auto step = std::chrono::milliseconds(std::min<std::int64_t>(poll_ms_, 1'000));
    while (clock_() < give_up_at) {
        {
            std::unique_lock<std::mutex> lock(wait_mu_);
            if (stop_requested_.load()) return false;
            wait_cv_.wait_for(lock, step);
            if (stop_requested_.load()) return false;
        }
        if (model_exists(name)) return true;
    }
    return false;
}

void LoopScheduler::fail_run(const LoopDefinition& loop,
                             const LoopRun& run,
                             const std::string& reason,
                             bool disable_loop,
                             const std::string& session_id) {
    StoreError error;
    store_.update_run_state(run.id, RunStatus::Failed, clock_(), reason, session_id,
                            {}, {}, &error);
    if (disable_loop) store_.set_loop_enabled(loop.id, false, clock_(), &error);
    LOG_WARN("[loop] run " + run.id + " failed: " + reason);
    if (session_id.empty()) return;
    std::lock_guard<std::mutex> lock(callbacks_->mu);
    callbacks_->finished_sessions.push_back(session_id);
}

void LoopScheduler::launch(const LoopDefinition& loop, const LoopRun& run, bool manual) {
    if (!model_exists(loop.model_name)) {
        // 账号模型找不到多半是暂时的(页面还没同步过来、退出了登录、换了账号),本次记失败、
        // 不停用任务;本地保存的模型找不到才是被删了,照旧停用。
        if (is_account_model_name(loop.model_name)) {
            if (!wait_for_account_model(loop.model_name)) {
                LOG_WARN("[loop] account model '" + loop.model_name + "' of loop " + loop.id +
                         " is not available");
                fail_run(loop, run, "account_model_unavailable");
                return;
            }
        } else {
            LOG_WARN("[loop] model '" + loop.model_name + "' of loop " + loop.id + " is not configured");
            fail_run(loop, run, "model_unavailable", !manual);
            return;
        }
    }
    const bool no_workspace = loop.workspace_cwd.empty();
    if (!no_workspace) {
        std::error_code ec;
        if (!std::filesystem::is_directory(path_from_utf8(loop.workspace_cwd), ec) || ec) {
            fail_run(loop, run, "workspace_unavailable", false);
            return;
        }
    }

    SessionOptions opts;
    opts.cwd = loop.workspace_cwd;
    opts.workspace_hash = loop.workspace_hash;
    opts.no_workspace = no_workspace;
    opts.model_name = loop.model_name;
    opts.permission_mode = loop.permission_mode;
    opts.loop_execution = true;
    opts.loop_id = loop.id;
    opts.loop_run_id = run.id;
    opts.loop_system_context = build_loop_system_context(loop, run, loop.workspace_cwd, {});

    std::string session_id;
    try {
        session_id = client_.create_session(opts);
    } catch (const std::exception& e) {
        fail_run(loop, run, std::string("session_create_failed: ") + e.what());
        return;
    }
    if (session_id.empty()) {
        fail_run(loop, run, "session_create_failed");
        return;
    }

    std::string execution_root = loop.workspace_cwd;
    std::string worktree_path;
    std::string worktree_branch;
    bool git_workspace = false;
    if (loop.use_worktree && !no_workspace) {
        // A .git marker without an installed/working git executable is treated
        // as a non-Git workspace. Once an opted-in Git workspace is detected,
        // worktree creation remains fail-closed.
        const auto git_probe =
            worktree::run_git({"rev-parse", "--is-inside-work-tree"}, loop.workspace_cwd);
        git_workspace =
            git_probe.ok() &&
            !worktree::find_canonical_git_root(loop.workspace_cwd).empty();
    }
    if (should_create_loop_worktree(loop, git_workspace)) {
        auto worktree = registry_.enter_worktree_for_web(session_id, {});
        if (!worktree.ok) {
            fail_run(loop, run, "worktree_create_failed: " + worktree.error, false, session_id);
            return;
        }
        worktree_path = worktree.worktree_path;
        worktree_branch = worktree.worktree_branch;
        execution_root = worktree_path;
        auto entry = registry_.acquire(session_id);
        if (entry && entry->loop) {
            entry->loop->set_loop_execution_policy({
                true, build_loop_system_context(loop, run, execution_root, worktree_branch)});
        }
    }

    // 写边界事后检测的基线:只有真的建了 worktree 才有"worktree 之外"可言;
    // 读不到(git 缺失 / 非仓库)就不检测,空基线会把整仓脏文件都算成本次写入。
    std::optional<std::vector<std::string>> workspace_baseline;
    if (!worktree_path.empty()) {
        workspace_baseline = worktree::list_status_lines(loop.workspace_cwd);
    }

    StoreError error;
    if (!store_.update_run_state(run.id, RunStatus::Running, clock_(), {}, session_id,
                                 worktree_path, worktree_branch, &error)) {
        client_.abort(session_id);
        return;
    }

    const auto state = callbacks_;
    auto subscription = client_.subscribe(session_id,
        [state, session_id, run_id = run.id, workspace_cwd = loop.workspace_cwd,
         workspace_baseline](const SessionEvent& event) {
            SessionClient::SubscriptionId unsubscribe_id = 0;
            RunStatus status = RunStatus::Running;
            std::string reason;
            bool persist = false;
            bool terminal = false;
            bool touch = false;
            const std::int64_t now = state->clock();
            {
                std::lock_guard<std::mutex> lock(state->mu);
                if (!state->active) return;
                auto& event_state = state->events[session_id];
                auto next = apply_loop_session_event(event, event_state, reason);
                if (!next) {
                    // 不改状态的事件也说明会话还在动:节流后刷新最后活动时间,页面据此判断卡住。
                    if (!loop_run_activity_due(event, event_state, now)) return;
                    touch = true;
                } else {
                    // 改状态时 update_run_state 顺带写了活动时间,节流从这里重新计。
                    event_state.last_activity_write_ms = now;
                    status = *next;
                    persist = true;
                    terminal = status == RunStatus::Completed || status == RunStatus::Failed;
                    if (terminal) {
                        auto it = state->subscriptions.find(session_id);
                        if (it != state->subscriptions.end()) {
                            unsubscribe_id = it->second;
                            state->subscriptions.erase(it);
                        }
                        state->events.erase(session_id);
                        state->finished_sessions.push_back(session_id);
                    }
                }
            }
            if (touch) {
                StoreError ignored;
                state->store->touch_run_activity(run_id, now, &ignored);
                return;
            }
            if (persist) {
                StoreError ignored;
                state->store->update_run_state(run_id, status, state->clock(), reason,
                                               session_id, {}, {}, &ignored);
            }
            if (terminal && workspace_baseline) {
                // 在发射 Done 的 agent 线程上同步跑一次 git status(有超时),
                // 只延迟这个会话的空闲通知,不另起线程与 store 生命周期赛跑。
                const auto touched =
                    detect_workspace_touched(workspace_cwd, *workspace_baseline);
                if (!touched.empty()) {
                    LOG_WARN("[loop] run " + run_id + " left " +
                             std::to_string(touched.size()) +
                             " changed path(s) in the main checkout outside its worktree");
                    StoreError ignored;
                    state->store->set_run_workspace_touched(run_id, touched, &ignored);
                }
            }
            if (terminal && unsubscribe_id != 0) {
                state->client->unsubscribe(session_id, unsubscribe_id);
            }
        });
    if (subscription == 0) {
        fail_run(loop, run, "session_subscribe_failed", false, session_id);
        client_.abort(session_id);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state->mu);
        if (!state->active) {
            client_.unsubscribe(session_id, subscription);
            return;
        }
        state->subscriptions[session_id] = subscription;
        state->events.try_emplace(session_id);
    }
    if (!client_.send_input(session_id, loop.prompt)) {
        client_.unsubscribe(session_id, subscription);
        {
            std::lock_guard<std::mutex> lock(state->mu);
            state->subscriptions.erase(session_id);
            state->events.erase(session_id);
        }
        fail_run(loop, run, "session_send_failed", false, session_id);
    }
    queue_old_session_cleanup(loop);
}

void LoopScheduler::queue_old_session_cleanup(const LoopDefinition& loop) {
    if (session_cleanup_mode(loop) == SessionCleanupMode::Off) return;
    if (std::find(cleanup_queue_.begin(), cleanup_queue_.end(), loop.id) == cleanup_queue_.end()) {
        cleanup_queue_.push_back(loop.id);
    }
}

bool LoopScheduler::cleanup_old_sessions_step() {
    // 一段的长短:到点的任务最多为它多等这么久。
    constexpr auto kCleanupSlice = std::chrono::milliseconds(200);
    StoreError error;
    if (!cleanup_job_) {
        if (cleanup_queue_.empty()) return false;
        const auto id = std::move(cleanup_queue_.front());
        cleanup_queue_.pop_front();
        const auto loop = store_.get_loop(id, &error);
        auto sessions = loop && session_cleanup_mode(*loop) != SessionCleanupMode::Off
            ? store_.list_run_sessions(id, &error, true) : std::vector<LoopRunSession>{};
        if (!error.code.empty()) LOG_WARN("[loop] skip old session cleanup for " + id + ": " + error.message);
        if (sessions.empty()) return true;
        cleanup_job_ = std::make_unique<LoopSessionCleanupJob>(*loop, std::move(sessions), registry_, client_);
    }
    const bool done = cleanup_job_->step(std::chrono::steady_clock::now() + kCleanupSlice);
    if (!store_.settle_run_sessions(cleanup_job_->take_settled_runs(), &error)) {
        LOG_WARN("[loop] failed to record cleaned sessions: " + error.message);
    }
    if (done) cleanup_job_.reset();
    return true;
}

bool LoopScheduler::release_finished_sessions_step() {
    // 一段的长短:到点的任务最多为它多等这么久。
    constexpr auto kReleaseSlice = std::chrono::milliseconds(200);
    const auto now = clock_();
    {
        std::lock_guard<std::mutex> lock(callbacks_->mu);
        for (auto& id : callbacks_->finished_sessions) {
            finished_sessions_.push_back({std::move(id), now + kFinishedSessionCheckMs});
        }
        callbacks_->finished_sessions.clear();
    }
    const auto deadline = std::chrono::steady_clock::now() + kReleaseSlice;
    while (!finished_sessions_.empty() && finished_sessions_.front().check_at_ms <= now) {
        auto session = std::move(finished_sessions_.front());
        finished_sessions_.pop_front();
        if (registry_.release_idle_session(session.id, session.last_seq) ==
            SessionRegistry::IdleRelease::InUse) {
            session.check_at_ms = now + kFinishedSessionCheckMs;
            finished_sessions_.push_back(std::move(session));
        }
        if (std::chrono::steady_clock::now() >= deadline) return true;
    }
    return false;
}

void LoopScheduler::run() {
    // 启动是在这条线程上同步做的(建会话、建 worktree),一次可能几十秒,
    // 同一批到点的任务排在后面等。从这批开始领(backlog_since)起到点的都照常运行,不算
    // 离线错过;积压超过这个上限的才算,避免进程在启动途中被挂起很久后把每一次都补跑出来。
    constexpr std::int64_t kLaunchBacklogLimitMs = 10 * 60 * 1000;
    // 任务库出错(被别的进程长时间占着写锁、读不出来)时,同一条错误最多每 10 分钟记一次。
    constexpr std::int64_t kStoreErrorLogMs = 10 * 60 * 1000;
    std::optional<std::int64_t> backlog_since;
    std::string logged_error;
    std::int64_t logged_error_at = 0;
    while (!stop_requested_.load()) {
        ClaimResult pending;
        std::uint64_t generation;
        {
            std::lock_guard<std::mutex> lock(wait_mu_);
            if (stop_requested_.load()) break;
            generation = change_generation_;
            if (!pending_runs_.empty()) {
                pending = std::move(pending_runs_.front());
                pending_runs_.pop_front();
            }
        }
        if (pending.loop && pending.run) {
            if (!backlog_since) backlog_since = clock_();
            launch(*pending.loop, *pending.run, true);
            continue;
        }
        const auto now = clock_();
        // 进程活着但线程晚醒(电脑休眠、启动积压)时,把明显过期的到点记为错过,
        // 宽限之内的照常运行。
        const auto live_from = backlog_since
            ? std::max(*backlog_since, now - kLaunchBacklogLimitMs) : now;
        StoreError missed_error;
        StoreError claim_error;
        StoreError next_error;
        store_.record_offline_missed(live_from - kLoopLiveWakeGraceMs, owner_id_, &missed_error);
        auto claim = store_.claim_due(now, owner_id_, &claim_error);
        if (claim.disposition == ClaimDisposition::Claimed && claim.loop && claim.run) {
            if (!backlog_since) backlog_since = now;
            LOG_INFO("[loop] starting run " + claim.run->id + " of loop " + claim.loop->id + ", " +
                     std::to_string(now - claim.run->scheduled_at_ms) + " ms after its scheduled time");
            launch(*claim.loop, *claim.run);
            continue;
        }
        backlog_since.reset();
        // 清理旧会话放在这里而不是启动任务时:要读的文件可能有几千个,同一时刻到点的其它
        // 任务都在这条线程上排队。每做一小段就回到开头,先看有没有任务要启动。
        if (cleanup_old_sessions_step() || release_finished_sessions_step()) continue;

        auto next = store_.earliest_next_run_at(&next_error);
        const StoreError* failed = !claim_error.code.empty() ? &claim_error
            : !missed_error.code.empty() ? &missed_error
            : !next_error.code.empty() ? &next_error : nullptr;
        const std::string failure = failed ? failed->code + ": " + failed->message : std::string{};
        if (!failure.empty() && (failure != logged_error || now - logged_error_at >= kStoreErrorLogMs)) {
            LOG_WARN("[loop] scheduler store error: " + failure);
            logged_error = failure;
            logged_error_at = now;
        }
        // 单次最多等一个轮询周期(见 kLoopSchedulerPollMs);库出错时按轮询周期退避,不空转。
        std::int64_t delay = poll_ms_;
        if (next && !failed) delay = std::clamp<std::int64_t>(*next - clock_(), 0, poll_ms_);
        std::unique_lock<std::mutex> lock(wait_mu_);
        if (stop_requested_.load()) break;
        // The synchronous wait owns no callback beyond this worker's stack.
        const auto changed = [&stop_requested = stop_requested_, &pending_runs = pending_runs_,
                              &change_generation = change_generation_, generation] {
            return stop_requested.load() || !pending_runs.empty() || change_generation != generation;
        };
        wait_cv_.wait_for(lock, std::chrono::milliseconds(delay), changed);
    }
}

} // namespace acecode::loop

// SessionRegistry 把会话移出内存的两条路:destroy(删除、归档、换出)立即停掉;
// release_idle_session 只放走没人在用的会话,之后随时能从记录恢复(定时任务跑完的会话靠它
// 归还线程和内存)。单独成文件让 session_registry.cpp 保持在行数基线内。
#include "session_registry.hpp"

#include "agent/agent_loop.hpp"
#include "environment/data_dir_migration.hpp"
#include "platform/power_inhibitor.hpp"
#include "session/session_storage.hpp"
#include "session/thread_goal_store.hpp"
#include "swarm_command.hpp"
#include "utils/logger.hpp"
#include "utils/scope_exit.hpp"

#include <algorithm>
#include <shared_mutex>
#include <utility>

namespace acecode {
namespace {

// 释放过的会话最多记住这么多个(每条约 2 KB)。更早的再打开时等同 daemon 重启之后。
constexpr std::size_t kReleasedSessionLimit = 2000;

bool has_active_goal(SessionEntry& entry) {
    const auto id = entry.sm->current_session_id();
    ThreadGoalStore* store = entry.sm->existing_goal_store();
    if (!store || id.empty()) return false;
    std::string error;
    const auto goal = store->get_thread_goal(id, &error);
    // 读不出来时当作有:恢复会话会让活动目标接着跑,不能冒这个险。
    return !error.empty() || (goal && goal->status == ThreadGoalStatus::Active);
}

// 网状蜂群的成员由 MeshAgentService 自己换出和恢复,这里不碰。
bool in_mesh_swarm(const SessionEntry& entry) {
    return !entry.sm->current_agent_path().empty() ||
           entry.sm->current_swarm_mode() == swarm_mode_name(SwarmMode::Mesh);
}

bool idle_and_unwatched(SessionEntry& entry) {
    return entry.loop && entry.sm && !entry.loop->has_background_activity() &&
           entry.loop->events().listener_count() <= entry.status_listeners.load() &&
           !in_mesh_swarm(entry) && !has_active_goal(entry);
}

// 停掉会话并交还写入租约。空闲会话的 meta 早已写盘;别的 daemon 刚把它归档或删掉时不再写,
// 否则手里的旧状态会让会话重新冒出来。
void retire(SessionEntry& entry) {
    entry.loop->shutdown();
    const auto on_disk = SessionStorage::read_meta(
        SessionStorage::meta_path(entry.sm->current_project_dir(), entry.id));
    entry.sm->end_current_session(/*flush_meta=*/!on_disk.id.empty() && !on_disk.archived);
}

} // namespace

bool SessionRegistry::destroy(const std::string& id, const SessionEntry* expected) {
    {
        // 正在释放的会话已经不在表里,但还在收尾写盘;调用方接着要删文件或改 meta,得等它完。
        std::unique_lock<std::mutex> lock(resume_inflight_mu_);
        resume_inflight_cv_.wait(lock, [&releasing = releasing_, &id] { return releasing.count(id) == 0; });
    }
    std::shared_ptr<SessionEntry> moved;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = entries_.find(id);
        if (it == entries_.end() || (expected && it->second.get() != expected)) return false;
        moved = std::move(it->second);
        entries_.erase(it);
    }
    if (deps_.power_guard) deps_.power_guard->release_session(id);
    // 析构走出锁外: AgentLoop::shutdown 会 join worker,可能耗时(等当前
    // tool 跑完)。在锁内会阻塞所有别的 create/lookup/destroy。
    if (moved && moved->loop) {
        moved->loop->abort();
        // Do not rely on the last shared_ptr to run AgentLoop's destructor.
        // A lifecycle caller may still hold an entry snapshot, but persistent
        // cleanup is safe as soon as this explicit external shutdown returns.
        moved->loop->shutdown();
    }
    if (moved && moved->sm) {
        // Finalize and invalidate the active writer even when another
        // subsystem (for example auto-title generation) still holds the
        // SessionEntry. Any late per-session update then observes an empty
        // active id instead of recreating files after a purge.
        moved->sm->end_current_session();
    }
    moved.reset();
    LOG_INFO("[registry] destroyed session " + id);
    return true;
}

SessionRegistry::IdleRelease SessionRegistry::release_idle_session(const std::string& id,
                                                                   std::uint64_t& last_seq) {
    // 数据目录迁移在复制文件,或者已经换到新目录、等着重启:这时不动会话的文件,下次再说。
    std::shared_lock<std::shared_mutex> migration(environment::data_dir_write_mutex(), std::try_to_lock);
    if (!migration.owns_lock() || environment::data_dir_writes_blocked()) return IdleRelease::InUse;
    if (!begin_creation()) return IdleRelease::NotLoaded;
    ScopeExit creation_finished([this] { end_creation(); });

    // 会话连同它的子代理一起放;子代理跟着主会话走,没有自己的生命周期。
    std::vector<std::shared_ptr<SessionEntry>> tree;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const auto found = entries_.find(id);
        if (found == entries_.end()) return IdleRelease::NotLoaded;
        tree.push_back(found->second);
        for (const auto& [child_id, entry] : entries_) {
            if (entry->parent_session_id == id) tree.push_back(entry);
        }
    }
    const auto all_idle = [&tree] {
        return std::all_of(tree.begin(), tree.end(),
                           [](const auto& entry) { return idle_and_unwatched(*entry); });
    };
    if (!all_idle()) return IdleRelease::InUse;
    const auto seq = tree.front()->loop->events().current_seq();
    if (seq != last_seq) {
        last_seq = seq;
        return IdleRelease::InUse;
    }

    std::vector<ReleasedSession> records;
    for (const auto& entry : tree) {
        ReleasedSession record;
        record.id = entry->id;
        record.options.cwd = entry->cwd;
        record.options.workspace_hash = entry->workspace_hash;
        record.options.no_workspace = entry->no_workspace;
        record.options.loop_execution = entry->loop_execution;
        record.options.loop_id = entry->loop_id;
        record.options.loop_run_id = entry->loop_run_id;
        record.options.loop_system_context = entry->loop->loop_execution_policy().system_context;
        records.push_back(std::move(record));
    }

    // 先摘出来、再复核、最后关停。摘出来以后没有人能再拿到这些会话,复核的结论才不会过期;
    // 持有 mu_ 时不能去问会话自己(事件回调会在会话的锁里反过来拿 mu_)。
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& entry : tree) {
            const auto found = entries_.find(entry->id);
            // 除了登记表和这里,还有别人拿着(某个请求处理到一半、侧边对话在生成):不放。
            if (found == entries_.end() || found->second != entry || entry.use_count() != 2) {
                return IdleRelease::InUse;
            }
        }
        std::lock_guard<std::mutex> inflight_lock(resume_inflight_mu_);
        for (const auto& entry : tree) {
            if (resume_inflight_.count(entry->id)) return IdleRelease::InUse;
        }
        for (const auto& entry : tree) {
            // 占住恢复的单飞名额:这时来恢复同一个会话的,等收尾完再重新加载。
            resume_inflight_.insert(entry->id);
            releasing_.insert(entry->id);
            entries_.erase(entry->id);
        }
        for (auto& record : records) remember_released_locked(std::move(record));
    }
    std::vector<std::string> ids;
    for (const auto& entry : tree) ids.push_back(entry->id);
    ScopeExit release_finished([this, &ids] {
        std::lock_guard<std::mutex> lock(resume_inflight_mu_);
        for (const auto& released : ids) {
            resume_inflight_.erase(released);
            releasing_.erase(released);
        }
        resume_inflight_cv_.notify_all();
    });
    const auto put_back = [this](const std::shared_ptr<SessionEntry>& entry) {
        std::lock_guard<std::mutex> lock(mu_);
        forget_released_locked(entry->id);
        entries_.emplace(entry->id, entry);
    };

    if (!all_idle() || tree.front()->loop->events().current_seq() != last_seq ||
        !tree.front()->loop->close_if_idle()) {
        for (const auto& entry : tree) put_back(entry);
        return IdleRelease::InUse;
    }
    for (std::size_t index = 0; index < tree.size(); ++index) {
        const auto& entry = tree[index];
        if (index > 0 && !entry->loop->close_if_idle()) {
            put_back(entry);
            continue;
        }
        if (deps_.power_guard) deps_.power_guard->release_session(entry->id);
        retire(*entry);
    }
    LOG_INFO("[registry] released idle session " + id + " (" + std::to_string(tree.size() - 1) +
             " sub-agent sessions)");
    return IdleRelease::Released;
}

std::shared_ptr<SessionEntry> SessionRegistry::acquire_or_restore(const std::string& id) {
    // 恢复好到取出来之间会话可能又被放掉,那就再恢复一次。会话被删掉时两边都查不到,进程要
    // 退出时恢复会失败,所以这个循环总会结束。
    while (true) {
        SessionOptions options;
        {
            // 两处必须在同一次持锁里查:放和恢复都在 mu_ 里把会话从一处挪到另一处,分两次查的话,
            // 中间正好挪完,就会两边都查不到,把还在的会话当成不存在。
            std::lock_guard<std::mutex> lock(mu_);
            if (const auto found = entries_.find(id); found != entries_.end()) return found->second;
            const auto* released = find_released_locked(id);
            if (!released) return nullptr;
            options.cwd = released->cwd;
            options.workspace_hash = released->workspace_hash;
            options.no_workspace = released->no_workspace;
        }
        try {
            if (!resume(id, options)) return nullptr;
        } catch (const std::exception& error) {
            LOG_WARN("[registry] failed to restore released session " + id + ": " + error.what());
            return nullptr;
        }
    }
}

const SessionOptions* SessionRegistry::find_released_locked(const std::string& id) const {
    const auto found = std::find_if(released_.begin(), released_.end(),
                                    [&id](const auto& item) { return item.id == id; });
    return found == released_.end() ? nullptr : &found->options;
}

void SessionRegistry::remember_released_locked(ReleasedSession session) {
    forget_released_locked(session.id);
    released_.push_back(std::move(session));
    if (released_.size() > kReleasedSessionLimit) released_.pop_front();
}

void SessionRegistry::forget_released_locked(const std::string& id) {
    const auto found = std::find_if(released_.begin(), released_.end(),
                                    [&id](const auto& item) { return item.id == id; });
    if (found != released_.end()) released_.erase(found);
}

} // namespace acecode

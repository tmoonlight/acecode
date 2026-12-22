#include "loop_session_cleanup.hpp"

#include "session/session_client.hpp"
#include "session/session_pin_store.hpp"
#include "session/session_storage.hpp"
#include "session/session_tree_purge.hpp"
#include "session_host/session_registry.hpp"
#include "session/session_writer_lease.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace acecode::loop {
namespace {

bool meta_exists(const LoopSessionStorage& storage) {
    std::error_code error;
    return std::filesystem::exists(
        path_from_utf8(SessionStorage::meta_path(storage.project_dir, storage.id)), error);
}

bool cleanup_session(const LoopSessionStorage& storage, const std::string& loop_id,
                     SessionCleanupMode mode, SessionRegistry& registry, SessionClient& client) {
    const auto& id = storage.id;
    const auto& dir = storage.project_dir;
    auto targets = mode == SessionCleanupMode::Delete
        ? session_tree_delete_order(dir, id) : std::vector<std::string>{id};
    const std::unordered_set<std::string> target_ids(targets.begin(), targets.end());
    if (mode == SessionCleanupMode::Delete) {
        // A not-yet-persisted child can still be starting. Defer the entire tree.
        for (const auto& info : client.list_sessions()) {
            if (target_ids.count(info.parent_session_id) && !target_ids.count(info.id)) return false;
        }
    }
    for (const auto& target : targets) {
        const auto entry = registry.acquire(target);
        if (entry && (!entry->loop || entry->loop->has_pending_work())) return false;
        // Retiring an idle entry can flush its metadata. Do not retire it when
        // a legacy process already owns the session, even if its heartbeat is old.
        if (entry) {
            const auto owner = SessionWriterLease::read(dir, target);
            if (owner && owner->pid > 0 && owner->pid != daemon::current_pid() &&
                daemon::is_pid_alive(owner->pid)) return false;
        }
    }

    std::vector<WriterLease> leases;
    for (const auto& target : targets) {
        if (const auto entry = registry.acquire(target)) {
            if (!entry->sm || entry->sm->current_project_dir() != dir ||
                !entry->loop || !entry->loop->close_if_idle()) return false;
            if (!registry.destroy(target, entry.get())) return false;
        }
        leases.emplace_back(dir, target);
        if (!leases.back().acquire_for_cleanup()) return false;
    }

    const auto pins = session_pins::read_pinned_sessions_state(storage.pinned_sessions_path);
    for (const auto& pinned : pins.session_ids) {
        if (target_ids.count(pinned)) return false;
    }
    const auto path = SessionStorage::meta_path(dir, id);
    auto meta = SessionStorage::read_meta(path);
    if (meta.id != id || meta.loop_id != loop_id || meta.archived || !meta.parent_session_id.empty()) return false;
    if (mode == SessionCleanupMode::Archive) {
        meta.archived = true;
        return SessionStorage::write_meta(path, meta);
    }

    // Only purge the exact set we own. A newly discovered child defers the tree.
    const auto order = session_tree_delete_order(dir, id);
    if (order.size() != target_ids.size() ||
        std::any_of(order.begin(), order.end(), [&](const auto& child) { return !target_ids.count(child); })) {
        return false;
    }
    std::string error;
    if (purge_sessions_in_order(dir, order, &error)) return true;
    LOG_WARN("[loop] failed to delete old session " + id + ": " + error);
    return false;
}

} // namespace

SessionCleanupMode session_cleanup_mode(const LoopDefinition& loop) {
    if (loop.auto_delete_old_sessions) return SessionCleanupMode::Delete;
    if (loop.auto_archive_old_sessions) return SessionCleanupMode::Archive;
    return SessionCleanupMode::Off;
}

bool OldSessionSelector::is_old(bool visible, bool busy) {
    if (!visible) return false;
    if (remaining_ > 0) {
        --remaining_;
        return false;
    }
    return !busy;
}

LoopSessionLocator::LoopSessionLocator(const LoopDefinition& loop, std::vector<LoopRunSession> runs,
                                       const std::string& no_workspace_cache_root)
    : loop_id_(loop.id), loop_cwd_(loop.workspace_cwd),
      root_(no_workspace_cache_root.empty() ? default_no_workspace_cache_root() : no_workspace_cache_root),
      runs_(std::move(runs)) {}

LoopSessionStorage LoopSessionLocator::default_location(const LoopRunSession& run) {
    const auto& cwd = run.workspace_cwd ? *run.workspace_cwd : loop_cwd_;
    LoopSessionStorage storage;
    if (cwd.empty()) {
        storage.project_dir = SessionStorage::get_project_dir(no_workspace_session_cwd(run.id, root_));
        storage.pinned_sessions_path = path_from_utf8(root_) / "pinned_sessions.json";
        storage.certain = true;
    } else {
        const auto [known, inserted] = by_cwd_.try_emplace(cwd);
        if (inserted) {
            std::error_code error;
            // 连不上的工作区算不出可靠的存储目录名,不能据此认定会话已经删掉。
            known->second.certain = std::filesystem::is_directory(path_from_utf8(cwd), error) && !error;
            known->second.project_dir = SessionStorage::get_project_dir(cwd);
            known->second.pinned_sessions_path =
                path_from_utf8(known->second.project_dir) / "pinned_sessions.json";
        }
        storage = known->second;
    }
    storage.id = run.id;
    return storage;
}

LoopSessionStorage LoopSessionLocator::locate(std::size_t index) {
    const auto& run = runs_[index];
    auto storage = default_location(run);
    // 老记录没记工作目录,任务后来可能换过工作区:默认位置没有就到所有项目里找。
    if (run.workspace_cwd || meta_exists(storage)) return storage;
    scan_projects_for_legacy_runs();
    if (const auto found = legacy_.find(run.id); found != legacy_.end()) return found->second;
    storage.certain = legacy_scan_complete_;
    return storage;
}

void LoopSessionLocator::scan_projects_for_legacy_runs() {
    if (std::exchange(legacy_scanned_, true)) return;
    namespace fs = std::filesystem;
    std::unordered_set<std::string> wanted;
    for (const auto& run : runs_) {
        if (!run.workspace_cwd && !meta_exists(default_location(run))) wanted.insert(run.id);
    }
    // Index legacy metadata by filename in a single pass. Only open files for
    // unresolved IDs; do not probe every project once per deleted historical run.
    const auto projects = path_from_utf8(get_acecode_dir()) / "projects";
    const std::string suffix = ".meta.json";
    std::error_code error;
    bool complete = true;
    for (fs::directory_iterator project(projects, error), end; !error && project != end && !wanted.empty(); project.increment(error)) {
        std::error_code entry_error;
        if (!project->is_directory(entry_error)) continue;
        for (fs::directory_iterator file(project->path(), entry_error); !entry_error && file != end; file.increment(entry_error)) {
            const auto name = path_to_utf8(file->path().filename());
            if (name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) continue;
            const auto found = wanted.find(name.substr(0, name.size() - suffix.size()));
            if (found == wanted.end()) continue;
            const auto meta = SessionStorage::read_meta(path_to_utf8(file->path()));
            if (meta.id != *found || meta.loop_id != loop_id_) {
                complete = false; // 认不出内容(多半正在写),别当成会话不在了
                continue;
            }
            LoopSessionStorage location;
            location.id = meta.id;
            location.project_dir = path_to_utf8(project->path());
            location.pinned_sessions_path =
                path_from_utf8(meta.no_workspace ? root_ : location.project_dir) / "pinned_sessions.json";
            location.certain = true;
            legacy_.emplace(meta.id, std::move(location));
            wanted.erase(found);
        }
        if (entry_error) complete = false;
    }
    legacy_scan_complete_ = complete && !error;
}

std::vector<LoopSessionStorage> loop_session_storage(const LoopDefinition& loop,
    const std::vector<LoopRunSession>& runs, const std::string& no_workspace_cache_root) {
    LoopSessionLocator locator(loop, runs, no_workspace_cache_root);
    std::vector<LoopSessionStorage> result;
    for (std::size_t i = 0; i < locator.size(); ++i) result.push_back(locator.locate(i));
    return result;
}

LoopSessionCleaner::LoopSessionCleaner(LoopDefinition loop, SessionRegistry& registry, SessionClient& client)
    : loop_(std::move(loop)), mode_(session_cleanup_mode(loop_)), registry_(registry), client_(client),
      selector_(loop_.keep_recent_sessions) {}

bool LoopSessionCleaner::visit(const LoopSessionStorage& storage) {
    if (mode_ == SessionCleanupMode::Off) return false;
    auto [pins, inserted] = pins_by_scope_.try_emplace(storage.pinned_sessions_path);
    if (inserted) {
        const auto saved = session_pins::read_pinned_sessions_state(storage.pinned_sessions_path);
        pins->second.insert(saved.session_ids.begin(), saved.session_ids.end());
    }
    const auto& id = storage.id;
    const auto entry = registry_.acquire(id);
    const auto path = SessionStorage::meta_path(storage.project_dir, id);
    const auto meta = SessionStorage::read_meta(path);
    if (meta.id.empty()) {
        std::error_code error;
        const bool missing = !std::filesystem::exists(path_from_utf8(path), error) && !error;
        if (missing && !entry) return storage.certain;
    } else if (meta.archived || meta.loop_id != loop_.id || !meta.parent_session_id.empty()) {
        return true;
    }
    const bool visible = (meta.id.empty() ? entry != nullptr : meta.id == id) && !pins->second.count(id);
    const bool busy = entry && entry->loop && entry->loop->has_pending_work();
    if (!selector_.is_old(visible, busy) ||
        !cleanup_session(storage, loop_.id, mode_, registry_, client_)) return false;
    (mode_ == SessionCleanupMode::Archive ? result_.archived : result_.deleted).push_back(id);
    return true;
}

LoopSessionCleanupResult cleanup_old_loop_sessions(
    const LoopDefinition& loop, const std::vector<LoopSessionStorage>& sessions,
    SessionRegistry& registry, SessionClient& client) {
    LoopSessionCleaner cleaner(loop, registry, client);
    for (const auto& storage : sessions) cleaner.visit(storage);
    return cleaner.result();
}

LoopSessionCleanupJob::LoopSessionCleanupJob(const LoopDefinition& loop, std::vector<LoopRunSession> runs,
                                             SessionRegistry& registry, SessionClient& client)
    : locator_(loop, std::move(runs), registry.no_workspace_cache_root()), cleaner_(loop, registry, client) {}

bool LoopSessionCleanupJob::step(std::chrono::steady_clock::time_point deadline) {
    while (next_ < locator_.size()) {
        const auto index = next_++;
        const auto& run = locator_.run(index);
        // 没结束的运行不打标:它的会话可能还没落盘,看起来像「不在了」。
        if (cleaner_.visit(locator_.locate(index)) && run.finished) settled_runs_.push_back(run.run_id);
        if (std::chrono::steady_clock::now() >= deadline) break;
    }
    return next_ >= locator_.size();
}

std::vector<std::string> LoopSessionCleanupJob::take_settled_runs() {
    return std::exchange(settled_runs_, {});
}

} // namespace acecode::loop

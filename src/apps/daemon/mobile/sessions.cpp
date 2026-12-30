#include "present.hpp"
#include "agent/agent_loop.hpp"
#include "session/permission_prompter.hpp"
#include "session/session_storage.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "utils/cwd_hash.hpp"
#include "web/server.hpp"
#include <algorithm>

namespace acecode::daemon {
using namespace ace::mobile;
namespace {
constexpr int rows_per_group = 40;
constexpr const char* tasks_id = "tasks";

bool session_id(const std::string& id) {
    return !id.empty() && id.size() <= 128 &&
        id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_") == std::string::npos;
}
} // namespace

bool presentation::accessible(const SessionEntry& entry, const std::string& dir) {
    return !dir.empty() && entry.cwd == dir && !entry.no_workspace && !entry.loop_execution &&
        entry.parent_session_id.empty() && entry.loop && entry.perm &&
        !entry.perm->is_dangerous() && entry.perm->mode() != PermissionMode::Yolo;
}

SessionBridge::SessionBridge(const BridgeServices& services, const Json& grant)
    : registry_(services.registry), client_(services.client), server_(services.server),
      ledger_(services.database), jobs_(services.jobs),
      local_(services.database.trusted()),
      everything_(local_ && flag(grant,"everything")), grant_(text(grant,"grant")) {
    for (const auto& [id, dir] : grant.at("projects").items())
        granted_[compute_cwd_hash(dir.get<std::string>())] = id;
}

SessionBridge::~SessionBridge() { leave(); }

// Phones name a group by the id in the last catalog. The desktop may have
// added a project since, so look again before refusing.
std::optional<SessionGroup> SessionBridge::group(const std::string& workspace) {
    if (!groups_.count(workspace)) catalog();
    const auto it = groups_.find(workspace);
    return it == groups_.end() ? std::nullopt : std::optional<SessionGroup>(it->second);
}

bool SessionBridge::accessible(const SessionEntry& entry, const SessionGroup& group) const {
    if (!entry.loop || !entry.perm || entry.perm->is_dangerous() || !entry.parent_session_id.empty()) return false;
    if (!local_ && (entry.loop_execution || entry.perm->mode() == PermissionMode::Yolo)) return false;
    if (group.tasks) return entry.no_workspace;
    return !entry.no_workspace && (entry.workspace_hash == group.hash || entry.cwd == group.cwd);
}

std::shared_ptr<SessionEntry> SessionBridge::open(const std::string& workspace, const std::string& session) {
    const auto target = group(workspace);
    if (!target || !session_id(session)) return {};
    auto entry = registry_.acquire(session);
    if (!entry) {
        const auto meta = server_.outlined_session(target->hash,session);
        if (!meta || meta->archived || !meta->parent_session_id.empty() ||
            (!local_ && (!meta->loop_id.empty() || meta->permission_mode == "yolo"))) return {};
        SessionOptions options;
        options.cwd = !target->tasks ? target->cwd :
            meta->cwd.empty() ? no_workspace_session_cwd(session) : meta->cwd;
        options.workspace_hash = target->hash;
        options.no_workspace = target->tasks;
        options.inherit_dangerous_mode = false;
        if (!client_.resume_session(session,options)) return {};
        entry = registry_.acquire(session);
    }
    return entry && accessible(*entry,*target) ? entry : nullptr;
}

Json SessionBridge::pending(SessionEntry& entry) const {
    Json rows = Json::array();
    if (entry.prompter) {
        for (auto& data : entry.prompter->snapshot_pending_requests())
            rows.push_back(presentation::approval(data,entry.loop->cwd()));
    }
    if (entry.ask_prompter) {
        for (auto& data : entry.ask_prompter->snapshot_pending_requests())
            rows.push_back(presentation::question(data));
    }
    return rows;
}

// One sidebar row. A scheduled task collapses its runs into a single row there,
// and opening it opens the newest run, so the phone gets that run directly.
Json SessionBridge::row(const Json& item, const SessionGroup& group) {
    const bool scheduled = flag(item,"sidebar_group");
    const auto& session = scheduled ? item.at("sidebar_latest_session") : item;
    const auto id = text(session,"id");
    auto title = scheduled ? text(item,"title") : text(session,"title");
    if (title.empty()) title = text(session,"title");
    if (title.empty()) title = text(session,"summary");
    Json out = {{"id",id},{"workspace",group.id},{"title",title},{"updated",text(session,"updated_at")},
                {"busy",flag(session,"busy")},{"attention",""},{"mode",text(session,"permission_mode")},
                {"unread",text(item,"attention_state") == "unread"},{"pinned",!item.contains("sidebar_key")},
                {"scheduled",scheduled || !text(session.value("loop_execution",Json::object()),"loop_id").empty()},
                {"alert",text(item,"loop_run_attention")},
                {"locator",digest(grant_ + "/" + group.id + "/" + id)}};
    if (session.contains("worktree") && session.at("worktree").is_object()) out["branch"] = text(session.at("worktree"),"branch");
    if (!flag(session,"active")) return local_ || out["mode"] != "yolo" ? out : Json();
    const auto entry = registry_.acquire(id);
    if (!entry || !accessible(*entry,group)) return {};
    const auto requests = pending(*entry);
    if (!requests.empty()) out["attention"] = requests.front().at("kind");
    return out;
}

Json SessionBridge::catalog() {
    auto workspaces = Json::array(), sessions = Json::array();
    std::map<std::string,SessionGroup> groups;
    const auto began = Clock::now();
    for (const auto& section : server_.session_outline(rows_per_group)) {
        SessionGroup group;
        group.hash = text(section,"workspace_hash");
        group.cwd = text(section,"cwd");
        group.tasks = flag(section,"no_workspace");
        const auto granted = granted_.find(group.hash);
        if (everything_) group.id = group.tasks ? std::string(tasks_id) : digest(group.cwd).substr(0,32);
        else if (!group.tasks && granted != granted_.end()) group.id = granted->second;
        else continue;
        workspaces.push_back({{"id",group.id},{"name",group.tasks ? std::string("任务") : text(section,"name")},
                              {"tasks",group.tasks}});
        for (const auto& item : section.at("sessions")) {
            if (!local_ && item.contains("loop_execution") &&
                !text(item.at("loop_execution"),"loop_id").empty()) continue;
            auto entry = row(item,group);
            if (!entry.is_null()) sessions.push_back(std::move(entry));
        }
        groups[group.id] = std::move(group);
    }
    groups_ = std::move(groups);
    // This thread also carries the phone's traffic, so a sidebar that is slow to
    // read is read less often and never takes more than a tenth of its time.
    const auto pause = std::chrono::seconds(watch_.empty() ? 3 : 12);
    refresh_ = Clock::now() + std::max<Clock::duration>(pause,10 * (Clock::now() - began));
    return {{"type","catalog"},{"ordered",local_},{"workspaces",workspaces},{"sessions",sessions}};
}

void SessionBridge::mark_read(const SessionEntry& entry) {
    if (local_) server_.mark_outlined_session_read(entry.no_workspace ? std::string() : entry.workspace_hash,
                                                   entry.id,entry.cwd);
}

Json SessionBridge::handle(const Json& request) {
    const auto kind = text(request,"type");
    auto out = Json::array();
    try {
        if (kind == "list") {
            last_catalog_ = catalog();
            out.push_back(last_catalog_);
        } else if (kind == "watch") {
            return watch(request);
        } else if (kind == "leave") {
            if (text(request,"watch") == watch_) leave();
        } else if (kind == "permission") {
            set_mode(request);
        } else if (kind == "options") {
            out.push_back(options(request));
        } else if (kind == "mention") {
            out.push_back(mention(request));
        } else if (kind == "configure") {
            if (auto refused = configure(request); !refused.is_null()) out.push_back(std::move(refused));
        } else if (kind == "upload") {
            out.push_back(upload(request));
        } else if (kind == "ask") {
            if (auto reply = desk(request); !reply.is_null()) out.push_back(std::move(reply));
        } else if (kind == "fetch") {
            out.push_back(file(request));
        } else if (kind == "older") {
            if (watch_.empty() || text(request,"watch") != watch_ || text(request,"before") != before_ ||
                text(request,"workspace") != workspace_ || text(request,"session") != session_ ||
                before_.empty() || !open(workspace_,session_)) throw std::runtime_error("invalid page");
            out.push_back(page(std::stoull(before_)));
        } else if (kind == "query") {
            out.push_back(ledger_.read(grant_,text(request,"operation")));
        } else {
            if (auto receipt = action(request); !receipt.is_null()) out.push_back(std::move(receipt));
        }
    } catch (...) {
        // Whoever asked for these waits for this type, not for a conversation error.
        if (kind == "options") return Json::array({{{"type",kind},{"workspace",text(request,"workspace")},{"error","denied"}}});
        if (kind == "ask") return Json::array({{{"type","reply"},{"id",text(request,"id")},{"error","denied"}}});
        if (kind == "mention") return Json::array({{{"type","matches"},{"id",text(request,"id")},{"error","denied"}}});
        out.push_back({{"type","error"},{"watch",text(request,"watch")},{"error","bad_request"}});
    }
    return out;
}
} // namespace acecode::daemon

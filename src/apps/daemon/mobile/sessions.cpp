#include "present.hpp"
#include "agent/agent_loop.hpp"
#include "session/permission_prompter.hpp"
#include "session/session_storage.hpp"
#include "session_host/local_session_client.hpp"
#include <algorithm>
#include <filesystem>
#include <set>

namespace acecode::daemon {
using namespace ace::mobile;
namespace fs = std::filesystem;
namespace {
bool eligible(const SessionMeta& meta, const std::string& dir) {
    return meta.cwd == dir && !meta.no_workspace && !meta.archived &&
        meta.loop_id.empty() && meta.parent_session_id.empty() && meta.permission_mode != "yolo";
}
} // namespace
bool presentation::accessible(const SessionEntry& entry, const std::string& dir) {
    return !dir.empty() && entry.cwd == dir && !entry.no_workspace && !entry.loop_execution &&
        entry.parent_session_id.empty() && entry.loop && entry.perm &&
        !entry.perm->is_dangerous() && entry.perm->mode() != PermissionMode::Yolo;
}

SessionBridge::SessionBridge(SessionRegistry& registry, LocalSessionClient& client,
                             Database& database, Json projects, std::string grant)
    : registry_(registry), client_(client), ledger_(database),
      projects_(std::move(projects)), grant_(std::move(grant)) {}

SessionBridge::~SessionBridge() { leave(); }

std::string SessionBridge::path(const std::string& workspace) const {
    if (!projects_.contains(workspace)) return {};
    auto dir = projects_.at(workspace).get<std::string>();
    std::error_code ec;
    if (!fs::is_directory(dir,ec) || fs::canonical(dir,ec).string() != dir || ec) return {};
    return dir;
}

std::shared_ptr<SessionEntry> SessionBridge::open(const std::string& workspace, const std::string& session) {
    auto dir = path(workspace);
    if (dir.empty() || session.empty() || session.size() > 128 ||
        session.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_") != std::string::npos)
        return {};
    auto entry = registry_.acquire(session);
    if (!entry) {
        const auto stored = SessionStorage::list_sessions(SessionStorage::get_project_dir(dir));
        if (std::none_of(stored.begin(),stored.end(),[&](const auto& meta) {
            return session == meta.id && eligible(meta,dir);
        })) return {};
        SessionOptions options;
        options.cwd = dir;
        options.inherit_dangerous_mode = false;
        if (!client_.resume_session(session,options)) return {};
        entry = registry_.acquire(session);
    }
    return entry && presentation::accessible(*entry,dir) ? entry : nullptr;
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

Json SessionBridge::catalog() {
    auto projects = Json::array(), sessions = Json::array();
    auto active = client_.list_sessions();
    std::set<std::string> seen;
    for (const auto& [workspace,value] : projects_.items()) {
        auto dir = path(workspace);
        if (dir.empty()) continue;
        projects.push_back({{"id",workspace},{"name",fs::path(dir).filename().string()}});
        for (auto& item : active) {
            if (item.cwd != dir) continue;
            seen.insert(item.id);
            auto entry = registry_.acquire(item.id);
            if (!entry || !presentation::accessible(*entry,dir)) continue;
            auto requests = pending(*entry);
            sessions.push_back({{"id",item.id},{"workspace",workspace},
                {"title",item.title.empty() ? item.summary : item.title},{"updated",item.updated_at},
                {"busy",item.busy},{"attention",requests.empty() ? "" : text(requests.front(),"kind")}});
        }
        for (const auto& meta : SessionStorage::list_sessions(SessionStorage::get_project_dir(dir))) {
            if (!eligible(meta,dir) || !seen.insert(meta.id).second) continue;
            sessions.push_back({{"id",meta.id},{"workspace",workspace},
                {"title",meta.title.empty() ? meta.summary : meta.title},{"updated",meta.updated_at},
                {"busy",false},{"attention",""}});
        }
    }
    for (auto& item : sessions) {
        item["locator"] = digest(grant_ + "/" + text(item,"workspace") + "/" + text(item,"id"));
    }
    std::sort(sessions.begin(),sessions.end(),[](const Json& a, const Json& b) {
        bool x = !text(a,"attention").empty(), y = !text(b,"attention").empty();
        if (x != y) return x;
        if (a.at("updated") == b.at("updated")) return a.at("id") < b.at("id");
        return a.at("updated") > b.at("updated");
    });
    refresh_ = Clock::now() + std::chrono::seconds(watch_.empty() ? 3 : 12);
    return {{"type","catalog"},{"workspaces",projects},{"sessions",sessions}};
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
        } else if (kind == "older") {
            if (watch_.empty() || text(request,"watch") != watch_ || text(request,"before") != before_ ||
                text(request,"workspace") != workspace_ || text(request,"session") != session_ ||
                before_.empty() || !open(workspace_,session_)) throw std::runtime_error("invalid page");
            out.push_back(page(std::stoull(before_)));
        } else if (kind == "query") {
            out.push_back(ledger_.read(grant_,text(request,"operation")));
        } else {
            out.push_back(action(request));
        }
    } catch (...) {
        out.push_back({{"type","error"},{"watch",text(request,"watch")},{"error","bad_request"}});
    }
    return out;
}
} // namespace acecode::daemon

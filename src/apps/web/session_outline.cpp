// 手机连接模块取会话用的入口(server.hpp 里 session_outline 等四个方法)。
//
// 手机上看到的会话要和电脑侧栏一致,所以这里直接用侧栏那份数据(sidebar_session_page):
// 哪些会话出现、顺序、置顶、未读、定时任务分组全部同源,不另写一套筛选规则。
// 谁能看到哪些项目由调用方(src/apps/daemon/mobile)按设备授权决定。

#include "server_impl.hpp"

#include "utils/state_file.hpp"

#include <algorithm>

namespace acecode::web {
using nlohmann::json;

namespace {

// 侧栏的排序方式(桌面端存在 state.json):manual / recent / name;没存过按手动。
std::string sidebar_sort_mode(const json& state, const char* section) {
    const auto prefs = state.find("desktop_sidebar_sort_v1");
    if (prefs == state.end() || !prefs->is_object()) return "manual";
    const auto mode = prefs->find(section);
    return mode != prefs->end() && mode->is_string() ? mode->get<std::string>() : "manual";
}

std::string newest_update(const json& sessions) {
    std::string newest;
    for (const auto& row : sessions) newest = std::max(newest, row.value("updated_at", std::string{}));
    return newest;
}

} // namespace

json WebServer::session_outline(int limit) const {
    json groups = json::array();
    if (!impl_ || !impl_->deps.workspace_registry) return groups;
    const auto& impl = *impl_;
    const auto state = read_state_json();
    const auto task_sort = sidebar_sort_mode(state, "tasks");
    const auto page_of = [&impl, limit, recent = task_sort == "recent"](
                             const desktop::WorkspaceMeta& ws, bool no_workspace) {
        return impl.sidebar_session_page(ws, no_workspace, limit, {}, {}, {}, recent);
    };
    impl.deps.workspace_registry->scan(impl.projects_dir());
    for (const auto& ws : impl.deps.workspace_registry->list()) {
        if (!ws.desktop_visible) continue;
        auto page = page_of(ws, false);
        groups.push_back({{"workspace_hash", ws.hash}, {"cwd", ws.cwd}, {"name", ws.name},
                          {"no_workspace", false}, {"has_more", page.value("has_more", false)},
                          {"sessions", std::move(page["sessions"])}});
    }
    const auto workspace_sort = sidebar_sort_mode(state, "workspaces");
    if (workspace_sort == "recent") {
        std::stable_sort(groups.begin(), groups.end(), [](const json& a, const json& b) {
            return newest_update(a["sessions"]) > newest_update(b["sessions"]);
        });
    } else if (workspace_sort == "name") {
        std::stable_sort(groups.begin(), groups.end(), [](const json& a, const json& b) {
            return a["name"].get_ref<const std::string&>() < b["name"].get_ref<const std::string&>();
        });
    }
    auto tasks = page_of({}, true);
    groups.push_back({{"workspace_hash", ""}, {"cwd", ""}, {"name", ""}, {"no_workspace", true},
                      {"has_more", tasks.value("has_more", false)},
                      {"sessions", std::move(tasks["sessions"])}});
    return groups;
}

std::optional<SessionMeta> WebServer::outlined_session(const std::string& workspace_hash,
                                                       const std::string& id) const {
    if (!impl_ || id.empty()) return std::nullopt;
    if (workspace_hash.empty()) return impl_->find_no_workspace_session_meta(id);
    if (!impl_->deps.workspace_registry) return std::nullopt;
    const auto ws = impl_->deps.workspace_registry->get(workspace_hash);
    if (!ws || !ws->desktop_visible) return std::nullopt;
    // find_session_meta_for_workspace 找不到时会再到无工作区会话里找;这里问的是
    // 「这个项目里有没有它」,别的分组的会话不能从这个项目进去。
    auto meta = impl_->find_session_meta_for_workspace(*ws, id);
    if (!meta || meta->no_workspace) return std::nullopt;
    return meta;
}

void WebServer::mark_outlined_session_read(const std::string& workspace_hash, const std::string& id,
                                           const std::string& cwd) {
    if (impl_ && !id.empty()) impl_->mark_session_read_status(id, workspace_hash, cwd, 0);
}

void WebServer::prepare_new_session(SessionOptions& options) {
    if (impl_) impl_->prepare_new_session_options(options);
}

} // namespace acecode::web

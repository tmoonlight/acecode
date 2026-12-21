#include "server_impl.hpp"

#include "session/session_load_metrics.hpp"
#include "session/session_pin_store.hpp"
#include "channels/core/host.hpp"
#include "loop/loop_store.hpp"
#include "web/handlers/channels_handler.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <set>
#include <string_view>

namespace acecode::web {
using nlohmann::json;

namespace {

// 侧栏列表内容的指纹。页面每 5 秒取一次列表,带上它上次拿到的指纹;内容没变就只
// 回一句「没变」,几千行会话不用再传一遍,页面也不用再处理一遍。
//
// timestamp_ms 不算进指纹:没有已读记录的会话,这个字段填的是「现在」,每次请求都
// 不一样。它只用来给状态排先后;状态真的变了,游标和已读 / 未读字段一定跟着变。
void mix_text(std::uint64_t& hash, std::string_view text) {
    for (const unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL; // FNV-1a 64
    }
    hash ^= 0xFF; // 分隔相邻的两段,"ab"+"c" 与 "a"+"bc" 不能算成一样
    hash *= 1099511628211ULL;
}

void mix_json(std::uint64_t& hash, const json& value) {
    if (value.is_object()) {
        mix_text(hash, "{");
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (it.key() == "timestamp_ms") continue;
            mix_text(hash, it.key());
            mix_json(hash, it.value());
        }
        mix_text(hash, "}");
    } else if (value.is_array()) {
        mix_text(hash, "[");
        for (const auto& item : value) mix_json(hash, item);
        mix_text(hash, "]");
    } else if (value.is_string()) {
        mix_text(hash, value.get_ref<const std::string&>());
    } else {
        mix_text(hash, value.dump());
    }
}

std::string content_revision(const json& body) {
    std::uint64_t hash = 14695981039346656037ULL;
    mix_json(hash, body);
    static const char* const digits = "0123456789abcdef";
    std::string out(16, '0');
    for (int index = 15; index >= 0; --index, hash >>= 4) out[index] = digits[hash & 0xF];
    return out;
}

// 行对应的定时任务运行:普通行看自己的 loop_execution,分组行看它最新的那次运行。
std::string sidebar_row_loop_run_id(const json& row) {
    const json* source = &row;
    if (row.value("sidebar_group", false)) {
        const auto latest = row.find("sidebar_latest_session");
        if (latest == row.end() || !latest->is_object()) return {};
        source = &*latest;
    }
    const auto loop = source->find("loop_execution");
    if (loop == source->end() || !loop->is_object()) return {};
    return loop->value("run_id", std::string{});
}

// 定时任务的运行失败、等确认或卡住时,给侧栏那一行带上 loop_run_attention,左侧状态点画成红色。
// 和定时任务页同一个口径(loop::run_attention),按这次请求的时刻推导。
void annotate_loop_run_attention(json& rows, const loop::LoopStore& store) {
    std::vector<std::string> ids;
    for (const auto& row : rows) {
        auto id = sidebar_row_loop_run_id(row);
        if (!id.empty()) ids.push_back(std::move(id));
    }
    if (ids.empty()) return;
    const auto runs = store.get_runs(ids);
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    for (auto& row : rows) {
        const auto found = runs.find(sidebar_row_loop_run_id(row));
        if (found == runs.end()) continue;
        if (const char* attention = loop::to_string(loop::run_attention(found->second, now))) {
            row["loop_run_attention"] = attention;
        }
    }
}

} // namespace

json WebServer::Impl::sidebar_session_page(const acecode::desktop::WorkspaceMeta& ws,
                                           bool no_workspace, int limit,
                                           std::set<std::string> expanded,
                                           const std::string& reveal,
                                           const json& move,
                                           bool recent_first) const {
    SessionLoadTimer timer("sidebar_tree", no_workspace ? "no-workspace" : ws.hash);
    timer.quiet_under_ms(kRoutineSessionLoadQuietMs);
    // 这里不拿全局锁:读 meta 是整个请求里最慢的一步(冷读每个文件几毫秒),缓存按
    // 目录各自加锁,一个项目读得慢、或者目录连不上,都不该让别的项目的列表跟着等。
    // 无工作区会话每个一个目录,走分批核对的那条路(no_workspace_sessions.cpp)。
    const std::string workspace_dir = no_workspace ? std::string{} : workspace_project_dir(ws);
    const auto metas = no_workspace ? no_workspace_session_metas()
                                    : sidebar_metadata_cache.read({workspace_dir});
    std::map<std::string, const SessionMeta*> by_id;
    json summaries = json::array();
    const auto pin_path = no_workspace ? no_workspace_pinned_sessions_path()
                                       : path_from_utf8(workspace_dir) / "pinned_sessions.json";
    const auto pins = session_pins::read_pinned_sessions_state(pin_path).session_ids;
    const std::set<std::string> pinned(pins.begin(), pins.end());
    std::map<std::string, json> active_bodies;
    std::map<std::string, std::string> active_storage_cwds;
    std::map<std::string, SessionMeta> active_metadata;
    const auto acceptable = [&](const SessionMeta& meta) {
        return !meta.archived && meta.parent_session_id.empty() && meta.no_workspace == no_workspace;
    };
    for (const auto& meta : metas) if (acceptable(meta)) by_id[meta.id] = &meta;
    if (deps.session_client) {
        for (const auto& session : deps.session_client->list_sessions()) {
            if (session.no_workspace != no_workspace || !session.parent_session_id.empty()) continue;
            if (!no_workspace && session.workspace_hash != ws.hash) continue;
            auto found = by_id.find(session.id);
            if (found == by_id.end()) {
                const auto existing = std::find_if(metas.begin(), metas.end(), [&](const auto& meta) { return meta.id == session.id; });
                if (existing != metas.end() && !acceptable(*existing)) continue;
                // An active worktree session can persist under its own cwd rather
                // than the registered workspace path. Preserve its real metadata.
                auto meta = no_workspace ? find_no_workspace_session_meta(session.id)
                    : std::optional<SessionMeta>{SessionStorage::read_meta(SessionStorage::meta_path(
                        session.cwd.empty() || session.cwd == ws.cwd ? workspace_dir
                                                                      : project_dir_for_cwd(session.cwd),
                        session.id))};
                if (meta && !meta->id.empty()) {
                    if (!acceptable(*meta)) continue;
                    active_metadata[session.id] = std::move(*meta);
                    by_id[session.id] = &active_metadata.at(session.id);
                    found = by_id.find(session.id);
                }
            }
            active_bodies[session.id] = session_info_to_json(session, found == by_id.end() ? nullptr : found->second);
            active_storage_cwds[session.id] = session.cwd;
        }
    }
    std::set<std::string> ids;
    for (const auto& [id, meta] : by_id) ids.insert(id);
    for (const auto& [id, body] : active_bodies) ids.insert(id);
    for (const auto& id : ids) {
        if (pinned.count(id)) continue;
        json summary;
        if (auto active = active_bodies.find(id); active != active_bodies.end()) {
            summary = {{"id", id}, {"created_at", active->second.value("created_at", "")},
                       {"updated_at", active->second.value("updated_at", "")},
                       {"loop_execution", active->second.value("loop_execution", json::object())}};
        } else {
            const auto& meta = *by_id.at(id);
            summary = {{"id", id}, {"created_at", meta.created_at}, {"updated_at", meta.updated_at},
                       {"loop_execution", {{"loop_id", meta.loop_id}}}};
        }
        summaries.push_back(std::move(summary));
    }
    const auto layout_path = pin_path.parent_path() / "sidebar_sessions.json";
    // 拖动分组是对布局文件「读出、改、写回」,两个同时进行的拖动要排队;只读的
    // 列表请求不排队(布局文件是整体替换写入的,读到的总是完整的一份)。
    std::unique_lock<std::mutex> layout_lock(sidebar_sessions_mu, std::defer_lock);
    if (move.is_object() && !move.empty()) layout_lock.lock();
    auto layout = read_sidebar_layout(layout_path);
    // 「最近更新」只是显示顺序:去掉手动排的顶层顺序,树自己就按更新时间从新到旧排。
    // 存盘的布局不动 —— 切回手动排序时,用户拖出来的顺序原样还在。
    const auto shown_tree = [&] {
        if (!recent_first) return build_sidebar_tree(summaries, layout);
        json by_time = layout;
        if (auto orders = by_time.find("orders"); orders != by_time.end() && orders->is_object()) orders->erase("");
        return build_sidebar_tree(summaries, by_time);
    };
    SidebarTree tree;
    std::vector<std::string> sources;
    if (move.is_object() && !move.empty()) {
        // 拖动改的是存盘的布局,在手动顺序的树上做;做完再换成要显示的那棵。
        tree = build_sidebar_tree(summaries, layout);
        std::string error;
        if (move.contains("sources")) {
            if (!move["sources"].is_array()) return {{"error", "SIDEBAR_INVALID_SOURCES"}};
            for (const auto& source : move["sources"]) {
                if (!source.is_string()) return {{"error", "SIDEBAR_INVALID_SOURCES"}};
                sources.push_back(source.get<std::string>());
            }
        } else if (move.contains("source") && move["source"].is_string()) {
            sources.push_back(move["source"].get<std::string>());
        }
        if (!move.contains("target") || !move["target"].is_string()
            || !move.contains("placement") || !move["placement"].is_string()) {
            return {{"error", "SIDEBAR_INVALID_PLACEMENT"}};
        }
        if (!move_sidebar_nodes(tree, layout, sources, move["target"].get<std::string>(),
                                move["placement"].get<std::string>(), error)) return {{"error", error}};
        if (!write_sidebar_layout(layout_path, layout, error)) return {{"error", "SIDEBAR_SAVE_FAILED"}, {"detail", error}};
    }
    tree = shown_tree();
    for (const auto& source : sources) {
        const auto& moved = tree.nodes.at(source);
        const auto root = moved.parent.empty() ? moved.key : moved.parent;
        if (!moved.parent.empty()) expanded.insert(moved.parent);
        const auto index = std::find(tree.roots.begin(), tree.roots.end(), root) - tree.roots.begin();
        if (limit > 0) limit = std::max(limit, static_cast<int>((index / 5 + 1) * 5));
    }
    for (const auto& [key, node] : tree.nodes) {
        if (reveal.empty() || node.session_id != reveal) continue;
        const auto root = node.parent.empty() ? key : node.parent;
        if (!node.parent.empty()) expanded.insert(node.parent);
        const auto index = std::find(tree.roots.begin(), tree.roots.end(), root) - tree.roots.begin();
        if (limit > 0) limit = std::max(limit, static_cast<int>((index / 5 + 1) * 5));
    }
    const auto body_for = [&](const std::string& id) {
        return active_bodies.count(id) ? active_bodies.at(id)
            : session_meta_to_json(*by_id.at(id), no_workspace ? std::string{} : ws.hash);
    };
    std::map<std::string, std::string> loop_names;
    if (deps.loop_store) {
        for (const auto& task : deps.loop_store->list_loops()) loop_names[task.id] = task.name;
    }
    json sessions = json::array();
    const auto scope = no_workspace ? std::string{} : ws.hash;
    // 一个会话的状态记录:活跃会话按它自己的 cwd 找(worktree 会话不在工作区目录下)。
    const auto record_of = [&](const std::string& id) {
        const auto active = active_bodies.find(id);
        const auto& cwd = active != active_bodies.end() ? active_storage_cwds.at(id) : by_id.at(id)->cwd;
        const bool busy = active != active_bodies.end() && active->second.value("busy", false);
        return std::pair<const std::string&, SessionAttentionRecord>{
            cwd, attention_record_for_session(scope, cwd, id, busy)};
    };
    // 只有状态、没有标题等内容的一行:折叠分组的成员、页外的任务都用它。
    const auto status_row = [&](const std::string& id, const std::string& cwd,
                                const SessionAttentionRecord& record) {
        auto status = attention_payload_for_record(id, scope, cwd, record);
        status["id"] = id;
        status["status_cursor"] = status["cursor"];
        status["no_workspace"] = no_workspace;
        return status;
    };
    const auto emit = [&](const SidebarNode& node, std::size_t rank) {
        auto body = body_for(node.session_id);
        if (node.group) {
            json members = json::array();
            bool unread = false;
            for (const auto& key : node.children) {
                // Collapsed groups need only attention summaries, not the full
                // session/expert/worktree serialization of every hidden row.
                const auto& id = tree.nodes.at(key).session_id;
                const auto [cwd, record] = record_of(id);
                auto status = status_row(id, cwd, record);
                unread = unread || status.value("state", std::string{}) == "unread";
                members.push_back(std::move(status));
            }
            // Opening a collapsed parent opens its newest member, so ship that
            // member's complete row: the header alone lacks title, model, worktree
            // and the real active flag that navigation needs.
            auto latest = std::move(body);
            body = {{"id", "sidebar-group:" + node.key}, {"title", loop_names[node.loop_id]},
                {"sidebar_group", true}, {"sidebar_group_name", loop_names[node.loop_id]},
                {"sidebar_members", std::move(members)}, {"sidebar_latest_session_id", node.session_id},
                {"created_at", latest.value("created_at", std::string{})}, {"updated_at", latest.value("updated_at", std::string{})},
                {"cwd", latest.value("cwd", std::string{})}, {"workspace_hash", no_workspace ? std::string{} : ws.hash},
                {"no_workspace", no_workspace}, {"active", false}, {"busy", false}, {"status", "idle"},
                {"attention_state", unread ? "unread" : "read"}, {"read_state", unread ? "unread" : "read"},
                {"loop_execution", {{"loop_id", node.loop_id}}}};
            body["sidebar_latest_session"] = std::move(latest);
        }
        body["sidebar_key"] = node.key;
        body["sidebar_parent_key"] = node.parent;
        body["sidebar_child_count"] = node.children.size();
        body["sidebar_rank"] = rank;
        body["sidebar_expanded"] = expanded.count(node.key) != 0;
        sessions.push_back(std::move(body));
    };
    const auto count = limit > 0 ? std::min(tree.roots.size(), static_cast<std::size_t>(limit)) : tree.roots.size();
    for (std::size_t rank = 0; rank < count; ++rank) {
        const auto& node = tree.nodes.at(tree.roots[rank]);
        emit(node, rank);
        if (expanded.count(node.key)) {
            for (std::size_t child = 0; child < node.children.size(); ++child) emit(tree.nodes.at(node.children[child]), child);
        }
    }
    for (const auto& id : pins) if (ids.count(id)) sessions.push_back(body_for(id));
    if (deps.channel_host) annotate_channel_bound(sessions, deps.channel_host->bound_sessions());
    if (deps.loop_store) annotate_loop_run_attention(sessions, *deps.loop_store);
    json body = {{"sessions", std::move(sessions)}, {"total", tree.roots.size()}, {"total_exact", true},
                 {"has_more", count < tree.roots.size()}, {"sidebar_tree", true}, {"visible_roots", count}};
    // 「任务」分区没有工作区那样的状态推送,页面只能从这份列表知道哪些任务未读、
    // 哪些在运行。列表按页取之后,排在这一页后面的任务不再有行,于是把其中未读的、
    // 正在内存里的单独列出来(只带状态和位置,不带标题等内容):分区标题上的未读点、
    // 任务栏角标、活跃会话的实时连接都靠它。这样的任务通常只有几个。
    if (no_workspace && count < tree.roots.size()) {
        json overflow = json::array();
        const auto place = [&](json& row, const SidebarNode& node, std::size_t rank) {
            row["sidebar_key"] = node.key;
            row["sidebar_parent_key"] = "";
            row["sidebar_child_count"] = node.children.size();
            row["sidebar_rank"] = rank;
            row["sidebar_expanded"] = expanded.count(node.key) != 0;
            overflow.push_back(std::move(row));
        };
        for (std::size_t rank = count; rank < tree.roots.size(); ++rank) {
            const auto& node = tree.nodes.at(tree.roots[rank]);
            if (!node.group) {
                const auto& id = node.session_id;
                const bool live = active_bodies.count(id) != 0;
                const auto [cwd, record] = record_of(id);
                // 先看记录再组装:组装一行要到会话注册表里查一次,几千个任务不能每个都查。
                if (!live && session_attention_state_for(record) != SessionAttentionState::Unread) continue;
                auto row = status_row(id, cwd, record);
                row["active"] = live;
                place(row, node, rank);
                continue;
            }
            json members = json::array();
            for (const auto& key : node.children) {
                const auto& id = tree.nodes.at(key).session_id;
                const auto [cwd, record] = record_of(id);
                if (session_attention_state_for(record) != SessionAttentionState::Unread) continue;
                members.push_back(status_row(id, cwd, record));
            }
            if (members.empty()) continue;
            json row = {{"id", "sidebar-group:" + node.key}, {"sidebar_group", true},
                        {"sidebar_members", std::move(members)}, {"sidebar_latest_session_id", node.session_id},
                        {"no_workspace", true}, {"active", false}, {"busy", false},
                        {"attention_state", "unread"}, {"read_state", "unread"}};
            place(row, node, rank);
        }
        if (!overflow.empty()) body["overflow"] = std::move(overflow);
    }
    return body;
}

crow::response WebServer::Impl::handle_sidebar_sessions(const crow::request& req,
                                                       const std::string& workspace_hash) {
    if (req.method == crow::HTTPMethod::Options) return cors_preflight(req);
    if (auto rejected = require_auth(req)) return std::move(*rejected);
    const auto respond = [&](int status, const json& body) {
        crow::response response(status, body.dump());
        response.add_header("Content-Type", "application/json");
        response.add_header("Cache-Control", "no-store");
        return with_cors(req, std::move(response));
    };
    const bool no_workspace = workspace_hash.empty();
    acecode::desktop::WorkspaceMeta ws;
    if (!no_workspace) {
        auto resolved = resolve_workspace(workspace_hash);
        if (!resolved) return respond(404, {{"error", "workspace not found"}});
        ws = *resolved;
    }
    try {
        std::set<std::string> expanded;
        if (const auto* raw = req.url_params.get("expanded")) {
            auto parsed = json::parse(raw);
            if (!parsed.is_array()) return respond(400, {{"error", "expanded array required"}});
            for (const auto& key : parsed) if (key.is_string()) expanded.insert(key.get<std::string>());
        }
        const auto* raw_reveal = req.url_params.get("reveal");
        const auto move = req.method == crow::HTTPMethod::POST ? json::parse(req.body) : json{};
        if (!move.is_null() && (!move.is_object() || (!move.contains("source") && !move.contains("sources"))
            || !move.contains("target") || !move.contains("placement"))) {
            return respond(400, {{"error", "source or sources, target and placement required"}});
        }
        const auto* raw_sort = req.url_params.get("sort");
        auto body = sidebar_session_page(ws, no_workspace, parse_session_list_limit(req.url_params.get("limit")),
                                         std::move(expanded), raw_reveal ? raw_reveal : "", move,
                                         raw_sort && std::string_view(raw_sort) == "recent");
        const auto error = body.value("error", std::string{});
        if (!error.empty()) return respond(error == "SIDEBAR_SAVE_FAILED" ? 500 : 409, body);
        const std::string revision = content_revision(body);
        const auto* known = req.method == crow::HTTPMethod::GET ? req.url_params.get("if_revision") : nullptr;
        if (known && revision == known) return respond(200, {{"unchanged", true}, {"revision", revision}});
        body["revision"] = revision;
        return respond(200, body);
    } catch (const json::exception&) {
        return respond(400, {{"error", "invalid sidebar request"}});
    }
}

} // namespace acecode::web

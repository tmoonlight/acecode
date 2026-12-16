#include "session_import.hpp"
#include "migration_util.hpp"

#include "session/opencode_import.hpp"
#include "session/session_storage.hpp"
#include "utils/atomic_file.hpp"
#include "utils/encoding.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <unordered_set>

namespace fs = std::filesystem;

namespace acecode::migration {

namespace {

using nlohmann::json;

std::mutex& ledger_mutex() {
    static std::mutex mu;
    return mu;
}

fs::path ledger_path(const MigrationEnvironment& env) {
    return path_from_utf8(env.acecode_data_dir) / "migrations" / "session-imports.json";
}

json read_ledger(const MigrationEnvironment& env) {
    auto doc = read_json_file(ledger_path(env));
    if (!doc || !doc->is_object()) return json{{"version", 1}, {"imports", json::array()}};
    if (!doc->contains("imports") || !(*doc)["imports"].is_array()) (*doc)["imports"] = json::array();
    return *doc;
}

bool session_files_exist(const std::string& project_dir, const std::string& session_id) {
    if (project_dir.empty() || session_id.empty()) return false;
    return file_exists(path_from_utf8(SessionStorage::session_path(project_dir, session_id))) &&
           file_exists(path_from_utf8(SessionStorage::meta_path(project_dir, session_id)));
}

std::string unique_session_id(const std::string& project_dir) {
    for (int i = 0; i < 100; ++i) {
        const std::string id = SessionStorage::generate_session_id();
        std::error_code ec;
        if (!fs::exists(path_from_utf8(SessionStorage::session_path(project_dir, id)), ec) &&
            !fs::exists(path_from_utf8(SessionStorage::meta_path(project_dir, id)), ec)) {
            return id;
        }
    }
    throw std::runtime_error("unable to allocate session id");
}

std::string first_user_text(const std::vector<ChatMessage>& messages) {
    for (const auto& message : messages) {
        if (message.role != "user" || message.content.empty()) continue;
        return message.content;
    }
    return {};
}

} // namespace

SessionLedger SessionLedger::load(const MigrationEnvironment& env) {
    SessionLedger ledger;
    std::lock_guard<std::mutex> lock(ledger_mutex());
    const json doc = read_ledger(env);
    for (const auto& entry : doc["imports"]) {
        if (!entry.is_object()) continue;
        Entry e;
        e.source = entry.value("source", std::string{});
        e.source_id = entry.value("source_id", std::string{});
        e.project_dir = entry.value("project_dir", std::string{});
        e.session_id = entry.value("session_id", std::string{});
        ledger.entries_.push_back(std::move(e));
    }
    return ledger;
}

bool SessionLedger::imported(const std::string& source, const std::string& source_id) const {
    for (const auto& e : entries_) {
        if (e.source == source && e.source_id == source_id &&
            session_files_exist(e.project_dir, e.session_id)) {
            return true;
        }
    }
    return false;
}

void SessionLedger::append(const MigrationEnvironment& env,
                           const ImportedSessionInfo& info,
                           const std::string& source_path,
                           const std::string& project_dir,
                           const std::string& session_id) {
    std::lock_guard<std::mutex> lock(ledger_mutex());
    json doc = read_ledger(env);
    doc["version"] = 1;
    doc["imports"].push_back(json{
        {"source", info.source},
        {"source_id", info.source_id},
        {"source_path", ensure_utf8(source_path)},
        {"project_dir", project_dir},
        {"session_id", session_id},
        {"imported_at", SessionStorage::now_iso8601()},
    });
    const fs::path path = ledger_path(env);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    atomic_write_file(path_to_utf8(path), doc.dump(2) + "\n");
}

void repair_tool_pairs(std::vector<ChatMessage>& messages) {
    std::vector<ChatMessage> out;
    out.reserve(messages.size());
    std::set<std::string> open_calls;     // 当前助手消息里还没收到结果的调用
    std::set<std::string> known_calls;    // 当前助手消息里的全部调用
    auto close_pending = [&open_calls, &known_calls, &out]() {
        for (const auto& id : open_calls) {
            ChatMessage placeholder;
            placeholder.role = "tool";
            placeholder.tool_call_id = id;
            placeholder.content = "(no result recorded)";
            out.push_back(std::move(placeholder));
        }
        open_calls.clear();
        known_calls.clear();
    };
    for (auto& message : messages) {
        if (message.role == "tool") {
            if (!known_calls.count(message.tool_call_id) || !open_calls.count(message.tool_call_id)) {
                continue;  // 找不到对应调用(或重复结果)的结果发给模型会报错
            }
            open_calls.erase(message.tool_call_id);
            out.push_back(std::move(message));
            continue;
        }
        close_pending();
        if (message.role == "assistant" && message.tool_calls.is_array()) {
            for (const auto& call : message.tool_calls) {
                const std::string id = call.value("id", std::string{});
                if (id.empty()) continue;
                open_calls.insert(id);
                known_calls.insert(id);
            }
        }
        out.push_back(std::move(message));
    }
    close_pending();
    messages = std::move(out);
}

std::string write_imported_session(const SessionImportTarget& target,
                                   const std::vector<ChatMessage>& messages,
                                   const ImportedSessionInfo& info,
                                   std::string* project_dir_out) {
    std::string id;
    std::string cwd = target.cwd;
    std::string project_dir = target.project_dir;
    std::error_code ec;
    if (target.no_workspace_cwd) {
        // 无工作区会话每个一个目录,目录名由会话 id 决定,所以先定 id。
        id = SessionStorage::generate_session_id();
        cwd = target.no_workspace_cwd(id);
        fs::create_directories(path_from_utf8(cwd), ec);
        project_dir = SessionStorage::get_project_dir(cwd);
    }
    if (project_dir.empty()) throw std::runtime_error("missing project directory");
    fs::create_directories(path_from_utf8(project_dir), ec);
    if (id.empty()) id = unique_session_id(project_dir);
    if (project_dir_out) *project_dir_out = project_dir;
    const std::string now = SessionStorage::now_iso8601();

    SessionMeta meta;
    meta.id = id;
    meta.cwd = cwd;
    meta.created_at = info.created_ms > 0 ? iso8601_from_ms(info.created_ms) : now;
    meta.updated_at = info.updated_ms > 0 ? iso8601_from_ms(info.updated_ms) : meta.created_at;
    meta.message_count = static_cast<int>(messages.size());
    meta.summary = SessionStorage::summarize_user_message_text(first_user_text(messages));
    meta.archived = info.archived;
    meta.title = !info.title.empty() ? truncate_title(info.title, 120)
                                     : (meta.summary.empty() ? std::string("Imported session") : meta.summary);
    meta.title_source = "imported";
    meta.turn_count = static_cast<int>(std::count_if(messages.begin(), messages.end(),
        [](const ChatMessage& m) { return m.role == "user"; }));
    meta.no_workspace = static_cast<bool>(target.no_workspace_cwd);

    SessionStorage::write_messages(SessionStorage::session_path(project_dir, id), messages);
    SessionStorage::write_meta(SessionStorage::meta_path(project_dir, id), meta);
    return id;
}

void mark_recent_sessions(MigrationScan& scan, const ScanOptions& options, std::int64_t now_ms) {
    const std::int64_t cutoff = now_ms - static_cast<std::int64_t>(options.recent_days) * 86400000LL;
    std::vector<MigrationItem*> sessions;
    for (auto& item : scan.items) {
        if (item.kind == "session") sessions.push_back(&item);
    }
    std::stable_sort(sessions.begin(), sessions.end(), [](const MigrationItem* a, const MigrationItem* b) {
        return a->updated_ms > b->updated_ms;
    });
    std::map<std::string, int> per_project;
    for (auto* item : sessions) {
        if (item->updated_ms < cutoff) continue;
        const std::string bucket = item->placement == "no_workspace"
            ? std::string("<no_workspace>")
            : path_compare_key(item->project.empty() ? item->cwd : item->project);
        int& count = per_project[bucket];
        if (count >= options.per_project) continue;
        ++count;
        item->recent = true;
        if (item->status == "ready") item->selected = true;
    }
}

namespace {

// 规范化(解析 junction)但保留大小写的路径,斜杠统一成 /。
std::string canonical_generic(const std::string& raw) {
    const std::string stripped = strip_extended_prefix(raw);
    std::error_code ec;
    fs::path p = path_from_utf8(stripped);
    fs::path normalized = fs::weakly_canonical(p, ec);
    if (ec || normalized.empty()) normalized = p;
    std::string text = path_to_utf8_generic(normalized.lexically_normal());
    std::replace(text.begin(), text.end(), '\\', '/');
    while (text.size() > 1 && text.back() == '/') text.pop_back();
    return text;
}

std::string lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool under(const std::string& key, const std::string& base_key) {
    return !base_key.empty() && key.size() > base_key.size() &&
           key.compare(0, base_key.size(), base_key) == 0 && key[base_key.size()] == '/';
}

bool date_folder(const std::string& name) {
    return name.size() >= 10 && std::isdigit(static_cast<unsigned char>(name[0])) &&
           name[4] == '-' && name[7] == '-';
}

} // namespace

SessionPlacement place_session_folder(const std::string& cwd, const MigrationEnvironment& env) {
    SessionPlacement out;
    if (cwd.empty()) {
        out.no_workspace = true;
        return out;
    }
    const std::string path = canonical_generic(cwd);
    const std::string key = lower_ascii(path);
    const std::string temp = env.temp_dir.empty() ? std::string{} : lower_ascii(canonical_generic(env.temp_dir));
    if (under(key, temp) || key.find("/scratch-workspaces/") != std::string::npos) {
        out.no_workspace = true;
        return out;
    }
    // 主目录:用户主目录,外加 Codex / Claude 数据目录的上一级(设了 CODEX_HOME 等变量时两者不同)。
    std::vector<std::string> homes;
    for (const std::string& candidate : {
             env.home,
             env.codex_home.empty() ? std::string{} : path_to_utf8(path_from_utf8(env.codex_home).parent_path()),
             env.claude_home.empty() ? std::string{} : path_to_utf8(path_from_utf8(env.claude_home).parent_path())}) {
        if (candidate.empty()) continue;
        const std::string home = lower_ascii(canonical_generic(candidate));
        if (std::find(homes.begin(), homes.end(), home) == homes.end()) homes.push_back(home);
    }
    for (const auto& home : homes) {
        if (under(key, home + "/appdata")) {
            out.no_workspace = true;
            return out;
        }
        const std::string codex_docs = home + "/documents/codex";
        if (under(key, codex_docs)) {
            const std::string rest = key.substr(codex_docs.size() + 1);
            if (date_folder(rest.substr(0, rest.find('/')))) {
                out.no_workspace = true;
                return out;
            }
        }
    }
    for (const char* marker : {"/.claude/worktrees/", "/.codex/worktrees/", "/.acecode/worktrees/"}) {
        const auto at = key.find(marker);
        if (at != std::string::npos && at > 0) {
            out.root = path.substr(0, at);
            return out;
        }
    }
    out.root = path;
    return out;
}

void apply_session_placement(MigrationScan& scan,
                             const MigrationEnvironment& env,
                             const MigrationTargetState& target,
                             bool allow_no_workspace) {
    for (auto& item : scan.items) {
        if (item.kind != "session") continue;
        SessionPlacement placement = place_session_folder(item.cwd, env);
        if (placement.no_workspace && !allow_no_workspace) {
            placement.no_workspace = false;
            placement.root = item.cwd.empty() ? std::string{} : canonical_generic(item.cwd);
        }
        const bool folder_problem = item.status == "unavailable" &&
            (item.reason == "folder_missing" || item.reason == "no_folder");
        if (placement.no_workspace) {
            item.placement = "no_workspace";
            item.project.clear();
            item.payload["no_workspace"] = true;
            if (folder_problem) {  // 草稿目录删了不要紧,会话照样能放进「无工作区」
                item.status = "ready";
                item.reason.clear();
            }
            continue;
        }
        item.project = placement.root;
        item.payload["project_root"] = placement.root;
        item.placement = target.registered_project_keys.count(path_compare_key(placement.root))
            ? "workspace" : "new_project";
        if (placement.root.empty()) continue;
        const bool exists = directory_exists(placement.root);
        if (folder_problem && exists) {
            item.status = "ready";
            item.reason.clear();
        } else if (item.status == "ready" && !exists) {
            item.status = "unavailable";
            item.reason = "folder_missing";
        }
    }
}

void scan_opencode_sessions(const MigrationEnvironment& env,
                            const MigrationTargetState& target,
                            MigrationScan& scan) {
    std::set<std::string> seen;
    for (const auto& database : env.opencode_databases) {
        std::string error;
        for (const auto& session : list_all_opencode_sessions(database, &error)) {
            if (!seen.insert(session.opencode_session_id).second) continue;
            MigrationItem item;
            item.kind = "session";
            item.id = "session:" + session.opencode_session_id;
            item.name = session.title.empty() ? session.opencode_session_id : session.title;
            item.cwd = strip_extended_prefix(session.directory);
            item.detail = display_path(item.cwd, env.home);
            item.updated_ms = session.time_updated_ms;
            item.archived = session.archived;
            item.payload = {
                {"database", database},
                {"session_id", session.opencode_session_id},
                {"title", session.title},
                {"created_ms", session.time_created_ms},
                {"updated_ms", session.time_updated_ms},
                {"archived", session.archived},
            };
            if (!directory_exists(item.cwd)) {
                item.status = "unavailable";
                item.reason = "folder_missing";
            } else if (target.project_dir_for_cwd &&
                       opencode_session_already_imported(target.project_dir_for_cwd(item.cwd), session)) {
                item.status = "imported";
            }
            scan.items.push_back(std::move(item));
        }
        if (!error.empty()) scan.warnings.push_back("opencode " + database + ": " + error);
    }
}

ItemOutcome import_session_item(const MigrationItem& item,
                                const SessionImportTarget& target,
                                const MigrationEnvironment& env) {
    ItemOutcome out;
    out.id = item.id;
    out.name = item.name;
    out.kind = item.kind;
    try {
        const std::string source = item.payload.value("source", std::string{});
        if (item.payload.contains("database")) {
            OpencodeImportOptions options;
            options.cwd = target.cwd;
            options.project_dir = target.project_dir;
            options.selected_session_ids_provided = true;
            options.selected_session_ids.push_back(item.payload.value("session_id", std::string{}));
            options.keep_source_times = true;
            const auto status = import_opencode_sessions_from_database(
                item.payload.value("database", std::string{}), options);
            if (status.imported > 0 && !status.session_ids.empty()) {
                out.outcome = "migrated";
                out.session_id = status.session_ids.front();
            } else if (status.failed > 0) {
                out.outcome = "failed";
                out.reason = status.error.empty() ? std::string("import_failed") : status.error;
            } else {
                out.outcome = "skipped";
                out.reason = status.total == 0 ? "imported" : "empty";
            }
            return out;
        }

        const std::string path = item.payload.value("path", std::string{});
        ConvertedSession converted;
        if (source != kSourceCodex) {
            converted = convert_claude_session_file(path);
        } else if (file_exists(path_from_utf8(path))) {
            converted = convert_codex_rollout_file(path);
        } else {
            converted = convert_codex_thread_items(item.payload.value("history_db", std::string{}),
                                                   item.payload.value("source_id", std::string{}));
        }
        repair_tool_pairs(converted.messages);
        if (converted.messages.empty()) {
            out.outcome = "skipped";
            out.reason = "empty";
            return out;
        }
        ImportedSessionInfo info;
        info.source = source;
        info.source_id = item.payload.value("source_id", std::string{});
        info.title = item.payload.value("title", std::string{});
        if (info.title.empty()) info.title = converted.title;
        info.created_ms = item.payload.value("created_ms", std::int64_t{0});
        info.updated_ms = item.payload.value("updated_ms", std::int64_t{0});
        info.archived = item.payload.value("archived", false);
        for (auto& message : converted.messages) {
            message.metadata["imported_from"] = {{"source", source}, {"session_id", info.source_id}};
        }
        std::string project_dir;
        out.session_id = write_imported_session(target, converted.messages, info, &project_dir);
        SessionLedger::append(env, info, path, project_dir, out.session_id);
        out.outcome = "migrated";
    } catch (const std::exception& e) {
        out.outcome = "failed";
        out.reason = ensure_utf8(e.what());
    }
    return out;
}

} // namespace acecode::migration

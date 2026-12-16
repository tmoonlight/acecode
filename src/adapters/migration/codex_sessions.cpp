// Codex 会话:列表取 ~/.codex/state_*.sqlite 的 threads 表(标题、工作目录、归档)。
// 正文优先读每个线程的 rollout-*.jsonl(response_item 是模型看到的内容);新版 Codex 会把
// 几天前的 rollout 压成 .jsonl.zst,这时改读 thread_history_*.sqlite 的 thread_items
// (按线程走索引,不整库扫)。子代理与审核线程(source 是 JSON)不单独导入;Codex 自己
// 从 Claude 导进来的线程跳过,免得和直接从 Claude 迁过来的出现两份。

#include "session_import.hpp"
#include "migration_util.hpp"

#include "platform/unique_sqlite.hpp"
#include "utils/encoding.hpp"
#include "utils/utf8_path.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <set>
#include <unordered_set>

namespace fs = std::filesystem;

namespace acecode::migration {

namespace {

using nlohmann::json;

const char* kImagePlaceholder = "[图片]";

std::string trim_copy(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    return s.substr(start);
}

// 记录里不少字段可能是 null(例如还没跑完的命令没有输出),value() 遇到 null 或类型不对会抛异常。
std::string str_field(const json& obj, const char* key, const std::string& fallback = {}) {
    if (!obj.is_object()) return fallback;
    const auto it = obj.find(key);
    return it != obj.end() && it->is_string() ? it->get<std::string>() : fallback;
}

// Codex 往 user 角色里塞的上下文(环境、AGENTS.md、图片包裹标签等)不是用户输入。
bool injected_user_text(const std::string& raw) {
    const std::string text = trim_copy(raw);
    if (text.empty()) return true;
    if (text.rfind("# AGENTS.md instructions for", 0) == 0) return true;
    if (text == "</image>" || text.rfind("<image ", 0) == 0) return true;
    if (text[0] != '<') return false;
    std::size_t k = 1;
    while (k < text.size() && (std::isalnum(static_cast<unsigned char>(text[k])) ||
                               text[k] == '_' || text[k] == '-')) {
        ++k;
    }
    if (k == 1 || k >= text.size() || (text[k] != '>' && text[k] != ' ')) return false;
    const std::string closing = "</" + text.substr(1, k - 1) + ">";
    return text.size() >= closing.size() &&
           text.compare(text.size() - closing.size(), closing.size(), closing) == 0;
}

std::string content_items_text(const json& items) {
    std::string out;
    if (!items.is_array()) return out;
    for (const auto& item : items) {
        if (!item.is_object()) continue;
        const std::string type = item.value("type", std::string{});
        std::string piece;
        if (type == "input_text" || type == "output_text" || type == "text") {
            piece = item.value("text", std::string{});
        } else if (type == "input_image" || type == "image") {
            piece = kImagePlaceholder;
        }
        if (piece.empty()) continue;
        if (!out.empty()) out += "\n";
        out += piece;
    }
    return out;
}

std::string tool_output_text(const json& output) {
    if (output.is_array()) return content_items_text(output);
    if (output.is_string()) {
        const std::string text = output.get<std::string>();
        // 旧版把结果包成 {"output": "...", "metadata": {...}}。
        if (!text.empty() && text[0] == '{') {
            try {
                const json inner = json::parse(text);
                if (inner.is_object() && inner.contains("output") && inner["output"].is_string()) {
                    return inner["output"].get<std::string>();
                }
            } catch (const std::exception&) {
            }
        }
        return text;
    }
    if (output.is_object() && output.contains("content")) return tool_output_text(output["content"]);
    return output.is_null() ? std::string{} : output.dump();
}

std::string user_message_text(const json& content) {
    std::string out;
    if (!content.is_array()) return out;
    for (const auto& item : content) {
        if (!item.is_object()) continue;
        const std::string type = item.value("type", std::string{});
        std::string piece;
        if (type == "input_text") {
            const std::string text = item.value("text", std::string{});
            if (injected_user_text(text)) continue;
            piece = trim_copy(text);
        } else if (type == "input_image") {
            piece = kImagePlaceholder;
        }
        if (piece.empty()) continue;
        if (!out.empty()) out += "\n";
        out += piece;
    }
    return out;
}

} // namespace

ConvertedSession convert_codex_rollout_file(const std::string& path) {
    ConvertedSession out;
    std::ifstream in(path_from_utf8(path), std::ios::binary);
    if (!in.is_open()) throw std::runtime_error("cannot open rollout file");

    ChatMessage assistant;
    bool has_assistant = false;
    auto ensure_assistant = [&has_assistant, &assistant](const std::string& timestamp) {
        if (has_assistant) return;
        assistant = ChatMessage{};
        assistant.role = "assistant";
        assistant.timestamp = timestamp;
        assistant.tool_calls = json::array();
        has_assistant = true;
    };
    auto flush_assistant = [&has_assistant, &assistant, &out]() {
        if (!has_assistant) return;
        if (!assistant.content.empty() || !assistant.tool_calls.empty()) {
            out.messages.push_back(std::move(assistant));
        }
        assistant = ChatMessage{};
        has_assistant = false;
    };

    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find("\"response_item\"") == std::string::npos) continue;
        json j;
        try {
            j = json::parse(line);
        } catch (const std::exception&) {
            continue;
        }
        if (!j.is_object() || j.value("type", std::string{}) != "response_item") continue;
        const json& p = j.contains("payload") ? j["payload"] : json();
        if (!p.is_object()) continue;
        const std::string timestamp = j.value("timestamp", std::string{});
        const std::string type = p.value("type", std::string{});
        if (type == "message") {
            const std::string role = p.value("role", std::string{});
            if (role == "user") {
                const std::string text = user_message_text(p.contains("content") ? p["content"] : json());
                if (text.empty()) continue;
                flush_assistant();
                ChatMessage user;
                user.role = "user";
                user.content = text;
                user.timestamp = timestamp;
                out.messages.push_back(std::move(user));
            } else if (role == "assistant") {
                const std::string text = content_items_text(p.contains("content") ? p["content"] : json());
                if (text.empty()) continue;
                // 已经有工具调用的助手消息后面又来正文,说明是新的一轮,另起一条。
                if (has_assistant && !assistant.tool_calls.empty()) flush_assistant();
                ensure_assistant(timestamp);
                if (!assistant.content.empty()) assistant.content += "\n\n";
                assistant.content += text;
            }
            continue;
        }
        if (type == "function_call" || type == "custom_tool_call" || type == "local_shell_call") {
            const std::string call_id = p.value("call_id", p.value("id", std::string{}));
            if (call_id.empty()) continue;
            std::string arguments;
            std::string name = p.value("name", std::string{});
            if (type == "function_call") {
                arguments = p.value("arguments", std::string{"{}"});
            } else if (type == "custom_tool_call") {
                arguments = json{{"input", p.value("input", std::string{})}}.dump();
            } else {
                name = "local_shell";
                arguments = p.contains("action") ? p["action"].dump() : std::string("{}");
            }
            ensure_assistant(timestamp);
            assistant.tool_calls.push_back(json{
                {"id", call_id},
                {"type", "function"},
                {"function", {{"name", name.empty() ? std::string("tool") : name}, {"arguments", arguments}}},
            });
            continue;
        }
        if (type == "function_call_output" || type == "custom_tool_call_output" ||
            type == "local_shell_call_output") {
            flush_assistant();
            ChatMessage tool;
            tool.role = "tool";
            tool.tool_call_id = p.value("call_id", std::string{});
            tool.content = tool_output_text(p.contains("output") ? p["output"] : json());
            tool.timestamp = timestamp;
            out.messages.push_back(std::move(tool));
            continue;
        }
        // reasoning(加密)、web_search_call 等不迁。
    }
    flush_assistant();
    return out;
}

namespace {

class ReadOnlyDb {
public:
    explicit ReadOnlyDb(const std::string& path) {
        if (sqlite3_open_v2(path.c_str(), db_.put(), SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
            db_.reset();
            return;
        }
        sqlite3_busy_timeout(db_.get(), 1000);
    }
    sqlite3* get() const { return db_.get(); }

private:
    platform::UniqueSqlite db_;
};

std::set<std::string> table_columns(sqlite3* db, const char* table) {
    std::set<std::string> columns;
    sqlite3_stmt* stmt = nullptr;
    const std::string sql = std::string("PRAGMA table_info(") + table + ");";
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) return columns;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* name = sqlite3_column_text(stmt, 1);
        if (name) columns.insert(reinterpret_cast<const char*>(name));
    }
    sqlite3_finalize(stmt);
    return columns;
}

std::string column_text(sqlite3_stmt* stmt, int column) {
    const unsigned char* raw = sqlite3_column_text(stmt, column);
    return raw ? reinterpret_cast<const char*>(raw) : std::string{};
}

// 选编号最大的 state_N.sqlite。
std::string latest_state_database(const fs::path& codex_home) {
    std::error_code ec;
    std::string best;
    long best_version = -1;
    for (const auto& entry : fs::directory_iterator(codex_home, ec)) {
        if (ec) break;
        const std::string name = path_to_utf8(entry.path().filename());
        if (name.rfind("state_", 0) != 0 || name.size() < 14 ||
            name.compare(name.size() - 7, 7, ".sqlite") != 0) {
            continue;
        }
        long version = 0;
        try {
            version = std::stol(name.substr(6, name.size() - 13));
        } catch (const std::exception&) {
            continue;
        }
        if (version > best_version) {
            best_version = version;
            best = path_to_utf8(entry.path());
        }
    }
    return best;
}

// Codex 从 Claude 导入过来的线程 id。
std::unordered_set<std::string> threads_imported_from_claude(const fs::path& codex_home) {
    std::unordered_set<std::string> ids;
    if (auto doc = read_json_file(codex_home / "external_agent_session_imports.json")) {
        if (doc->contains("records") && (*doc)["records"].is_array()) {
            for (const auto& r : (*doc)["records"]) {
                if (r.is_object() && r.contains("imported_thread_id") && r["imported_thread_id"].is_string()) {
                    ids.insert(r["imported_thread_id"].get<std::string>());
                }
            }
        }
    }
    if (auto doc = read_json_file(codex_home / "claude-cowork-import-history.json")) {
        if (doc->contains("records") && (*doc)["records"].is_array()) {
            for (const auto& r : (*doc)["records"]) {
                if (r.is_object() && r.contains("importedThreadId") && r["importedThreadId"].is_string()) {
                    ids.insert(r["importedThreadId"].get<std::string>());
                }
            }
        }
    }
    return ids;
}

struct CodexThread {
    std::string id;
    std::string rollout_path;
    std::string cwd;
    std::string title;
    std::int64_t created_ms = 0;
    std::int64_t updated_ms = 0;
    bool archived = false;
};

std::vector<CodexThread> threads_from_database(const std::string& database, std::string* error) {
    std::vector<CodexThread> threads;
    ReadOnlyDb db(database);
    if (!db.get()) {
        if (error) *error = "cannot open " + database;
        return threads;
    }
    const auto cols = table_columns(db.get(), "threads");
    for (const char* required : {"id", "rollout_path", "cwd", "source"}) {
        if (!cols.count(required)) {
            if (error) *error = std::string("threads table lacks ") + required;
            return threads;
        }
    }
    auto pick = [&cols](std::initializer_list<const char*> names, const char* fallback) {
        for (const char* n : names) {
            if (cols.count(n)) return std::string(n);
        }
        return std::string(fallback);
    };
    const std::string created = cols.count("created_at_ms") ? "created_at_ms"
        : (cols.count("created_at") ? "created_at * 1000" : "0");
    const std::string updated = cols.count("updated_at_ms") ? "updated_at_ms"
        : (cols.count("updated_at") ? "updated_at * 1000" : "0");
    const std::string sql =
        "SELECT id, rollout_path, cwd, source, " +
        std::string(cols.count("name") ? "COALESCE(name, '')" : "''") + ", " +
        (cols.count("title") ? "COALESCE(title, '')" : "''") + ", " +
        pick({"first_user_message"}, "''") + ", " +
        created + ", " + updated + ", " +
        (cols.count("archived") ? "COALESCE(archived, 0)" : "0") +
        " FROM threads ORDER BY " + updated + " DESC;";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db.get(), sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        if (error) *error = sqlite3_errmsg(db.get());
        return threads;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const std::string source = column_text(stmt, 3);
        if (!source.empty() && source[0] == '{') continue;  // 子代理 / 审核线程
        CodexThread t;
        t.id = column_text(stmt, 0);
        t.rollout_path = column_text(stmt, 1);
        t.cwd = strip_extended_prefix(column_text(stmt, 2));
        std::string name = column_text(stmt, 4);
        std::string title = column_text(stmt, 5);
        std::string first = column_text(stmt, 6);
        t.title = !name.empty() ? name : (!title.empty() ? title : first);
        t.created_ms = sqlite3_column_int64(stmt, 7);
        t.updated_ms = sqlite3_column_int64(stmt, 8);
        t.archived = sqlite3_column_int(stmt, 9) != 0;
        if (!t.id.empty()) threads.push_back(std::move(t));
    }
    sqlite3_finalize(stmt);
    return threads;
}

// 没有状态库的旧版 Codex:逐个读 rollout 文件的第一行 session_meta。
std::vector<CodexThread> threads_from_rollouts(const fs::path& codex_home) {
    std::vector<CodexThread> threads;
    for (const char* sub : {"sessions", "archived_sessions"}) {
        const fs::path root = codex_home / sub;
        std::error_code ec;
        if (!fs::is_directory(root, ec)) continue;
        for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code e;
            if (!it->is_regular_file(e)) continue;
            const std::string name = path_to_utf8(it->path().filename());
            if (name.rfind("rollout-", 0) != 0 || path_to_utf8(it->path().extension()) != ".jsonl") continue;
            std::ifstream in(it->path(), std::ios::binary);
            std::string first;
            if (!std::getline(in, first)) continue;
            try {
                const json meta = json::parse(first);
                if (!meta.is_object() || str_field(meta, "type") != "session_meta") continue;
                const json p = meta.contains("payload") ? meta["payload"] : json();
                if (!p.is_object()) continue;
                const json source = p.contains("source") ? p["source"] : json();
                if (source.is_object()) continue;  // 子代理
                CodexThread t;
                t.id = str_field(p, "id");
                t.rollout_path = path_to_utf8(it->path());
                t.cwd = strip_extended_prefix(str_field(p, "cwd"));
                t.created_ms = ms_from_iso8601(str_field(p, "timestamp"));
                t.updated_ms = file_mtime_ms(it->path());
                t.archived = std::string(sub) == "archived_sessions";
                if (!t.id.empty()) threads.push_back(std::move(t));
            } catch (const std::exception&) {
                continue;
            }
        }
    }
    return threads;
}

// 新版 Codex 把超过几天的 rollout 压成 .jsonl.zst,同时把每个线程的条目投影进
// thread_history_N.sqlite 的 thread_items(界面用的那份:userMessage / agentMessage /
// commandExecution / fileChange / mcpToolCall …)。rollout 读不到时从这里转换,不用解压。
std::string latest_numbered_database(const fs::path& codex_home, const char* prefix) {
    std::error_code ec;
    std::string best;
    long best_version = -1;
    const std::string head = prefix;
    for (const auto& entry : fs::directory_iterator(codex_home, ec)) {
        if (ec) break;
        const std::string name = path_to_utf8(entry.path().filename());
        if (name.rfind(head, 0) != 0 || name.size() <= head.size() + 7 ||
            name.compare(name.size() - 7, 7, ".sqlite") != 0) {
            continue;
        }
        long version = 0;
        try {
            version = std::stol(name.substr(head.size(), name.size() - head.size() - 7));
        } catch (const std::exception&) {
            continue;
        }
        if (version > best_version) {
            best_version = version;
            best = path_to_utf8(entry.path());
        }
    }
    return best;
}

std::unordered_set<std::string> threads_with_history_items(const std::string& database) {
    std::unordered_set<std::string> ids;
    if (database.empty()) return ids;
    ReadOnlyDb db(database);
    if (!db.get()) return ids;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db.get(), "SELECT DISTINCT thread_id FROM thread_items;", -1, &stmt, nullptr) != SQLITE_OK) {
        return ids;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) ids.insert(column_text(stmt, 0));
    sqlite3_finalize(stmt);
    return ids;
}

std::string history_user_text(const json& content) {
    std::string out;
    if (!content.is_array()) return out;
    for (const auto& part : content) {
        if (!part.is_object()) continue;
        const std::string type = str_field(part, "type");
        std::string piece;
        if (type == "text") piece = trim_copy(str_field(part, "text"));
        else if (type.find("mage") != std::string::npos) piece = kImagePlaceholder;
        if (piece.empty()) continue;
        if (!out.empty()) out += "\n";
        out += piece;
    }
    return out;
}

std::string mcp_result_text(const json& item) {
    if (item.contains("error") && !item["error"].is_null()) {
        const json& error = item["error"];
        if (error.is_object() && error.contains("message") && error["message"].is_string()) {
            return "Error: " + error["message"].get<std::string>();
        }
        return "Error: " + (error.is_string() ? error.get<std::string>() : error.dump());
    }
    const json result = item.contains("result") ? item["result"] : json();
    if (result.is_object() && result.contains("content")) {
        std::string out;
        for (const auto& part : result["content"]) {
            if (!part.is_object()) continue;
            std::string piece = str_field(part, "text");
            if (piece.empty() && str_field(part, "type").find("image") != std::string::npos) {
                piece = kImagePlaceholder;
            }
            if (piece.empty()) continue;
            if (!out.empty()) out += "\n";
            out += piece;
        }
        if (!out.empty()) return out;
    }
    return result.is_null() ? std::string{} : result.dump();
}

std::string file_change_text(const json& changes) {
    std::string out;
    if (!changes.is_array()) return changes.is_null() ? std::string{} : changes.dump();
    for (const auto& change : changes) {
        if (!change.is_object()) continue;
        std::string kind = "update";
        if (change.contains("kind") && change["kind"].is_object()) {
            kind = str_field(change["kind"], "type", kind);
        }
        out += "*** " + kind + ": " + str_field(change, "path") + "\n";
        const std::string diff = str_field(change, "diff");
        if (!diff.empty()) out += diff + (diff.back() == '\n' ? "" : "\n");
    }
    return out;
}

} // namespace

ConvertedSession convert_codex_thread_items(const std::string& database, const std::string& thread_id) {
    ConvertedSession out;
    ReadOnlyDb db(database);
    if (!db.get()) throw std::runtime_error("cannot open codex thread history");
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db.get(),
            "SELECT item_type, item_json FROM thread_items WHERE thread_id = ? ORDER BY rollout_ordinal;",
            -1, &stmt, nullptr) != SQLITE_OK) {
        throw std::runtime_error(sqlite3_errmsg(db.get()));
    }
    sqlite3_bind_text(stmt, 1, thread_id.c_str(), -1, SQLITE_TRANSIENT);

    ChatMessage assistant;
    bool has_assistant = false;
    std::vector<ChatMessage> pending_results;
    auto flush = [&has_assistant, &assistant, &pending_results, &out]() {
        if (has_assistant && (!assistant.content.empty() || !assistant.tool_calls.empty())) {
            out.messages.push_back(std::move(assistant));
        }
        for (auto& r : pending_results) out.messages.push_back(std::move(r));
        pending_results.clear();
        assistant = ChatMessage{};
        has_assistant = false;
    };
    auto open_assistant = [&has_assistant, &assistant]() {
        if (has_assistant) return;
        assistant = ChatMessage{};
        assistant.role = "assistant";
        assistant.tool_calls = json::array();
        has_assistant = true;
    };
    auto add_tool = [&open_assistant, &assistant, &pending_results](
                        const std::string& id, const std::string& name,
                        const json& arguments, const std::string& result) {
        open_assistant();
        assistant.tool_calls.push_back(json{
            {"id", id},
            {"type", "function"},
            {"function", {{"name", name}, {"arguments", arguments.dump()}}},
        });
        ChatMessage tool;
        tool.role = "tool";
        tool.tool_call_id = id;
        tool.content = result;
        pending_results.push_back(std::move(tool));
    };

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const std::string type = column_text(stmt, 0);
        json item;
        try {
            item = json::parse(column_text(stmt, 1));
        } catch (const std::exception&) {
            continue;
        }
        if (!item.is_object()) continue;
        const std::string id = str_field(item, "id");
        if (type == "userMessage") {
            const std::string text = history_user_text(item.contains("content") ? item["content"] : json());
            if (text.empty()) continue;
            flush();
            ChatMessage user;
            user.role = "user";
            user.content = text;
            out.messages.push_back(std::move(user));
        } else if (type == "agentMessage") {
            const std::string text = str_field(item, "text");
            if (text.empty()) continue;
            if (!pending_results.empty()) flush();
            open_assistant();
            if (!assistant.content.empty()) assistant.content += "\n\n";
            assistant.content += text;
        } else if (id.empty()) {
            continue;
        } else if (type == "commandExecution") {
            std::string result = str_field(item, "aggregatedOutput");
            if (item.contains("exitCode") && item["exitCode"].is_number_integer() && item["exitCode"].get<int>() != 0) {
                result += "\n(exit code " + std::to_string(item["exitCode"].get<int>()) + ")";
            }
            add_tool(id, "shell", json{{"command", str_field(item, "command")},
                                       {"cwd", str_field(item, "cwd")}}, result);
        } else if (type == "fileChange") {
            add_tool(id, "apply_patch",
                     json{{"input", file_change_text(item.contains("changes") ? item["changes"] : json())}},
                     str_field(item, "status"));
        } else if (type == "mcpToolCall") {
            const std::string name = "mcp__" + str_field(item, "server", "mcp") + "__" +
                                     str_field(item, "tool", "tool");
            add_tool(id, name, item.contains("arguments") ? item["arguments"] : json::object(), mcp_result_text(item));
        } else if (type == "webSearch") {
            const json results = item.contains("results") ? item["results"] : json();
            add_tool(id, "web_search", json{{"query", str_field(item, "query")}},
                     results.is_null() ? std::string{} : results.dump());
        } else if (type == "imageView") {
            add_tool(id, "view_image", json{{"path", str_field(item, "path")}}, kImagePlaceholder);
        }
        // reasoning / sleep / contextCompaction / 子代理活动等不迁。
    }
    sqlite3_finalize(stmt);
    flush();
    return out;
}

void scan_codex_sessions(const MigrationEnvironment& env, MigrationScan& scan) {
    const fs::path home = path_from_utf8(env.codex_home);
    std::error_code ec;
    if (!fs::is_directory(home, ec)) return;
    std::vector<CodexThread> threads;
    const std::string database = latest_state_database(home);
    if (!database.empty()) {
        std::string error;
        threads = threads_from_database(database, &error);
        if (!error.empty()) scan.warnings.push_back("codex state: " + error);
    }
    if (threads.empty()) threads = threads_from_rollouts(home);

    const std::string history = latest_numbered_database(home, "thread_history_");
    const auto with_items = threads_with_history_items(history);
    const auto from_claude = threads_imported_from_claude(home);
    const SessionLedger ledger = SessionLedger::load(env);
    std::set<std::string> seen;
    for (const auto& t : threads) {
        if (!seen.insert(t.id).second || from_claude.count(t.id)) continue;
        MigrationItem item;
        item.kind = "session";
        item.id = "session:" + t.id;
        item.name = truncate_title(t.title.empty() ? t.id : t.title);
        item.cwd = t.cwd;
        item.detail = display_path(t.cwd, env.home);
        item.updated_ms = t.updated_ms;
        item.archived = t.archived;
        item.payload = {
            {"source", kSourceCodex},
            {"source_id", t.id},
            {"path", strip_extended_prefix(t.rollout_path)},
            {"title", t.title},
            {"created_ms", t.created_ms},
            {"updated_ms", t.updated_ms},
            {"archived", t.archived},
        };
        const bool has_items = with_items.count(t.id) > 0;
        if (has_items) item.payload["history_db"] = history;
        if (ledger.imported(kSourceCodex, t.id)) {
            item.status = "imported";
        } else if (!file_exists(path_from_utf8(strip_extended_prefix(t.rollout_path))) && !has_items) {
            item.status = "unavailable";
            item.reason = "source_missing";
        } else if (t.cwd.empty()) {
            item.status = "unavailable";
            item.reason = "no_folder";
        } else if (!directory_exists(t.cwd)) {
            item.status = "unavailable";
            item.reason = "folder_missing";
        }
        scan.items.push_back(std::move(item));
    }
}

} // namespace acecode::migration

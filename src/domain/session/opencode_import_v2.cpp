#include "opencode_import_v2.hpp"

#include <sqlite3.h>

#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace acecode::opencode_v2 {

namespace {

using nlohmann::json;

class Stmt {
public:
    Stmt(sqlite3* db, const std::string& sql) {
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt_, nullptr) != SQLITE_OK) {
            throw std::runtime_error(std::string("prepare opencode query failed: ") + sqlite3_errmsg(db));
        }
    }
    ~Stmt() {
        if (stmt_) sqlite3_finalize(stmt_);
    }
    Stmt(const Stmt&) = delete;
    Stmt& operator=(const Stmt&) = delete;

    void bind(int index, const std::string& value) {
        sqlite3_bind_text(stmt_, index, value.c_str(), -1, SQLITE_TRANSIENT);
    }
    bool step() {
        const int rc = sqlite3_step(stmt_);
        if (rc == SQLITE_ROW) return true;
        if (rc == SQLITE_DONE) return false;
        throw std::runtime_error(std::string("read opencode query failed: ") +
                                 sqlite3_errmsg(sqlite3_db_handle(stmt_)));
    }
    std::string text(int column) const {
        const unsigned char* raw = sqlite3_column_text(stmt_, column);
        return raw ? reinterpret_cast<const char*>(raw) : std::string{};
    }
    std::int64_t i64(int column) const {
        if (sqlite3_column_type(stmt_, column) == SQLITE_NULL) return 0;
        return static_cast<std::int64_t>(sqlite3_column_int64(stmt_, column));
    }

private:
    sqlite3_stmt* stmt_ = nullptr;
};

bool has_table(sqlite3* db, const char* name) {
    Stmt stmt(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?;");
    stmt.bind(1, name);
    return stmt.step();
}

bool has_column(sqlite3* db, const char* table, const char* column) {
    Stmt stmt(db, std::string("PRAGMA table_info(") + table + ");");
    while (stmt.step()) {
        if (stmt.text(1) == column) return true;
    }
    return false;
}

json parse_or_null(const std::string& text) {
    if (text.empty()) return nullptr;
    try {
        return json::parse(text);
    } catch (const std::exception&) {
        return nullptr;
    }
}

std::string iso8601(std::int64_t ms) {
    if (ms <= 0) return {};
    const auto tp = std::chrono::system_clock::time_point(std::chrono::milliseconds(ms));
    const std::time_t t = std::chrono::system_clock::to_time_t(tp);
    std::tm tm_buf{};
#ifdef _WIN32
    gmtime_s(&tm_buf, &t);
#else
    gmtime_r(&t, &tm_buf);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_buf, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

json import_metadata(const OpencodeSourceSession& source, const std::string& message_id) {
    return json{{"imported_from_opencode", {
        {"source_database", source.source_database},
        {"source_identity", source.source_identity},
        {"session_id", source.opencode_session_id},
        {"message_id", message_id},
    }}};
}

std::string content_text(const json& content) {
    if (content.is_string()) return content.get<std::string>();
    std::string out;
    if (!content.is_array()) return out;
    for (const auto& item : content) {
        if (!item.is_object()) continue;
        std::string piece = item.value("text", std::string{});
        if (piece.empty() && item.value("type", std::string{}) != "text") {
            piece = "[" + item.value("type", std::string{"content"}) + "]";
        }
        if (piece.empty()) continue;
        if (!out.empty()) out += "\n";
        out += piece;
    }
    return out;
}

std::string error_text(const json& error) {
    if (error.is_string()) return error.get<std::string>();
    if (error.is_object()) {
        if (error.contains("message") && error["message"].is_string()) return error["message"].get<std::string>();
        if (error.contains("data") && error["data"].is_object() &&
            error["data"].contains("message") && error["data"]["message"].is_string()) {
            return error["data"]["message"].get<std::string>();
        }
    }
    return error.is_null() ? std::string("error") : error.dump();
}

} // namespace

bool is_v2_schema(sqlite3* db) {
    return has_table(db, "session_v2") && has_table(db, "session_message");
}

std::vector<OpencodeSourceSession> query_sessions(sqlite3* db,
                                                  const std::string& database_path,
                                                  const std::string& source_identity,
                                                  bool skip_children) {
    const bool has_parts = has_table(db, "session_part");
    const bool has_archived = has_column(db, "session_v2", "time_archived");
    const bool has_parent = has_column(db, "session_v2", "parent_id");
    std::string sql =
        "SELECT s.id, COALESCE(s.directory, ''), COALESCE(s.title, ''), COALESCE(s.model, ''), "
        "s.time_created, s.time_updated, " +
        std::string(has_archived ? "COALESCE(s.time_archived, 0), " : "0, ") +
        "(SELECT COUNT(*) FROM session_message m WHERE m.session_id = s.id), " +
        std::string(has_parts ? "(SELECT COUNT(*) FROM session_part p WHERE p.session_id = s.id) " : "0 ") +
        "FROM session_v2 s";
    if (skip_children && has_parent) sql += " WHERE s.parent_id IS NULL";
    sql += " ORDER BY s.time_updated DESC, s.id DESC;";
    Stmt stmt(db, sql);
    std::vector<OpencodeSourceSession> sessions;
    while (stmt.step()) {
        OpencodeSourceSession s;
        s.source_database = database_path;
        s.source_identity = source_identity;
        s.opencode_session_id = stmt.text(0);
        s.directory = stmt.text(1);
        s.title = stmt.text(2);
        const json model = parse_or_null(stmt.text(3));
        if (model.is_object()) {
            s.model = model.value("id", std::string{});
            s.provider = model.value("providerID", std::string{});
        }
        s.time_created_ms = stmt.i64(4);
        s.time_updated_ms = stmt.i64(5);
        s.time_archived_ms = stmt.i64(6);
        s.archived = s.time_archived_ms > 0;
        s.message_count = static_cast<int>(stmt.i64(7));
        s.part_count = static_cast<int>(stmt.i64(8));
        if (s.opencode_session_id.empty() || s.message_count <= 0) continue;
        sessions.push_back(std::move(s));
    }
    return sessions;
}

std::vector<ChatMessage> convert_messages(sqlite3* db, const OpencodeSourceSession& source) {
    const bool has_parts = has_table(db, "session_part");
    Stmt messages(db,
        "SELECT id, type, time_created, data FROM session_message "
        "WHERE session_id = ? ORDER BY seq ASC;");
    messages.bind(1, source.opencode_session_id);

    std::vector<ChatMessage> out;
    while (messages.step()) {
        const std::string message_id = messages.text(0);
        const std::string type = messages.text(1);
        const std::string timestamp = iso8601(messages.i64(2));
        const json data = parse_or_null(messages.text(3));
        if (type == "user") {
            std::string text = data.is_object() ? data.value("text", std::string{}) : std::string{};
            if (data.is_object() && data.contains("files") && data["files"].is_array()) {
                for (std::size_t i = 0; i < data["files"].size(); ++i) {
                    if (!text.empty()) text += "\n";
                    text += "[附件]";
                }
            }
            if (text.empty()) continue;
            ChatMessage user;
            user.role = "user";
            user.content = text;
            user.uuid = message_id;
            user.timestamp = timestamp;
            user.metadata = import_metadata(source, message_id);
            out.push_back(std::move(user));
            continue;
        }
        if (type != "assistant") continue;  // synthetic / system / compaction / shell 等不迁

        std::vector<json> parts;
        if (has_parts) {
            Stmt part_rows(db,
                "SELECT data FROM session_part WHERE message_id = ? ORDER BY ordinal ASC;");
            part_rows.bind(1, message_id);
            while (part_rows.step()) {
                json part = parse_or_null(part_rows.text(0));
                if (part.is_object()) parts.push_back(std::move(part));
            }
        }
        if (parts.empty() && data.is_object() && data.contains("content") && data["content"].is_array()) {
            for (const auto& part : data["content"]) {
                if (part.is_object()) parts.push_back(part);
            }
        }

        ChatMessage assistant;
        assistant.role = "assistant";
        assistant.uuid = message_id;
        assistant.timestamp = timestamp;
        assistant.tool_calls = json::array();
        assistant.metadata = import_metadata(source, message_id);
        std::vector<ChatMessage> results;
        for (const auto& part : parts) {
            const std::string part_type = part.value("type", std::string{});
            if (part_type == "text") {
                const std::string text = part.value("text", std::string{});
                if (text.empty()) continue;
                if (!assistant.content.empty()) assistant.content += "\n\n";
                assistant.content += text;
            } else if (part_type == "reasoning") {
                const std::string text = part.value("text", std::string{});
                if (text.empty()) continue;
                if (!assistant.reasoning_content.empty()) assistant.reasoning_content += "\n\n";
                assistant.reasoning_content += text;
            } else if (part_type == "tool") {
                const json state = part.value("state", json::object());
                const std::string status = state.value("status", std::string{});
                if (status != "completed" && status != "error") continue;
                const std::string call_id = part.value("id", std::string{});
                if (call_id.empty()) continue;
                assistant.tool_calls.push_back(json{
                    {"id", call_id},
                    {"type", "function"},
                    {"function", {
                        {"name", part.value("name", std::string{"opencode_tool"})},
                        {"arguments", state.contains("input") ? state["input"].dump() : std::string("{}")},
                    }},
                });
                ChatMessage tool;
                tool.role = "tool";
                tool.tool_call_id = call_id;
                tool.timestamp = timestamp;
                tool.content = status == "completed"
                    ? content_text(state.contains("content") ? state["content"] : json())
                    : error_text(state.contains("error") ? state["error"] : json());
                tool.metadata = import_metadata(source, message_id);
                results.push_back(std::move(tool));
            }
        }
        if (assistant.content.empty() && assistant.reasoning_content.empty() && assistant.tool_calls.empty()) {
            continue;
        }
        out.push_back(std::move(assistant));
        for (auto& r : results) out.push_back(std::move(r));
    }
    return out;
}

} // namespace acecode::opencode_v2

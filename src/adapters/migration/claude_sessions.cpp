// Claude Code 会话:~/.claude/projects/<编码后的目录>/<会话 id>.jsonl。
// 一行一条记录;对话沿 parentUuid 连成链(回退 / 重试会留下分叉),压缩处的
// compact_boundary 记录用 logicalParentUuid 接回压缩前的历史。转换时从最后一条
// 主线消息沿链往回走,只取 user / assistant;思考块、侧链(子代理)、元消息丢掉。

#include "session_import.hpp"
#include "migration_util.hpp"

#include "utils/encoding.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace acecode::migration {

namespace {

using nlohmann::json;

const char* kImagePlaceholder = "[图片]";

// 行首就是 "type" 的记录(请求日志、队列操作等)大多与对话无关,不解析整行。
std::string leading_type(const std::string& line) {
    static const std::string prefix = "{\"type\":\"";
    if (line.compare(0, prefix.size(), prefix) != 0) return {};
    const auto end = line.find('"', prefix.size());
    if (end == std::string::npos) return {};
    return line.substr(prefix.size(), end - prefix.size());
}

bool wanted_leading_type(const std::string& type) {
    return type.empty() || type == "user" || type == "assistant" || type == "system" ||
           type == "custom-title" || type == "ai-title" || type == "summary" ||
           type == "attachment";
}

void erase_tag_blocks(std::string& text, const std::string& tag) {
    const std::string open = "<" + tag;
    const std::string close = "</" + tag + ">";
    while (true) {
        const auto start = text.find(open);
        if (start == std::string::npos) return;
        const auto end = text.find(close, start);
        if (end == std::string::npos) {
            text.erase(start);
            return;
        }
        text.erase(start, end + close.size() - start);
    }
}

std::string tag_content(const std::string& text, const std::string& tag) {
    const std::string open = "<" + tag + ">";
    const std::string close = "</" + tag + ">";
    const auto start = text.find(open);
    if (start == std::string::npos) return {};
    const auto end = text.find(close, start + open.size());
    if (end == std::string::npos) return {};
    return text.substr(start + open.size(), end - start - open.size());
}

std::string trim_copy(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    return s.substr(start);
}

// 用户输入里去掉系统提醒;斜杠命令还原成 "/命令 参数";本地命令输出整条不要。
std::string clean_user_text(std::string text) {
    if (text.find("<local-command-stdout>") != std::string::npos ||
        text.find("<local-command-stderr>") != std::string::npos ||
        text.find("<local-command-caveat>") != std::string::npos) {
        return {};
    }
    const std::string command = trim_copy(tag_content(text, "command-name"));
    if (!command.empty()) {
        const std::string args = trim_copy(tag_content(text, "command-args"));
        std::string out = command[0] == '/' ? command : "/" + command;
        if (!args.empty()) out += " " + args;
        return out;
    }
    erase_tag_blocks(text, "system-reminder");
    return trim_copy(text);
}

std::string block_text(const json& content) {
    if (content.is_string()) return content.get<std::string>();
    std::string out;
    if (!content.is_array()) return out;
    for (const auto& block : content) {
        if (!block.is_object()) continue;
        const std::string type = block.value("type", std::string{});
        std::string piece;
        if (type == "text") piece = block.value("text", std::string{});
        else if (type == "image") piece = kImagePlaceholder;
        if (piece.empty()) continue;
        if (!out.empty()) out += "\n";
        out += piece;
    }
    return out;
}

struct Node {
    std::string uuid;
    std::string parent;
    std::string logical_parent;
    std::string type;
    bool sidechain = false;
    int entry = -1;  // entries 下标,只有 user / assistant 有
};

struct Entry {
    std::string type;
    json message;
    std::string timestamp;
    bool skip = false;
};

struct ParsedFile {
    std::vector<Node> nodes;
    std::vector<Entry> entries;
    std::string custom_title;
    std::string ai_title;
    std::string summary;
};

ParsedFile parse_claude_file(const std::string& path) {
    ParsedFile parsed;
    std::ifstream in(path_from_utf8(path), std::ios::binary);
    if (!in.is_open()) throw std::runtime_error("cannot open session file");
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (!wanted_leading_type(leading_type(line))) continue;
        json j;
        try {
            j = json::parse(line);
        } catch (const std::exception&) {
            continue;
        }
        if (!j.is_object()) continue;
        const std::string type = j.value("type", std::string{});
        if (type == "custom-title") {
            parsed.custom_title = j.value("customTitle", parsed.custom_title);
            continue;
        }
        if (type == "ai-title") {
            parsed.ai_title = j.value("aiTitle", parsed.ai_title);
            continue;
        }
        if (type == "summary") {
            parsed.summary = j.value("summary", parsed.summary);
            continue;
        }
        const std::string uuid = j.value("uuid", std::string{});
        if (uuid.empty()) continue;
        Node node;
        node.uuid = uuid;
        if (j.contains("parentUuid") && j["parentUuid"].is_string()) node.parent = j["parentUuid"].get<std::string>();
        if (j.contains("logicalParentUuid") && j["logicalParentUuid"].is_string()) {
            node.logical_parent = j["logicalParentUuid"].get<std::string>();
        }
        node.type = type;
        node.sidechain = j.value("isSidechain", false);
        if ((type == "user" || type == "assistant") && j.contains("message")) {
            Entry entry;
            entry.type = type;
            entry.message = std::move(j["message"]);
            entry.timestamp = j.value("timestamp", std::string{});
            entry.skip = j.value("isMeta", false) || j.value("isCompactSummary", false) ||
                         j.value("isVisibleInTranscriptOnly", false) ||
                         j.value("isApiErrorMessage", false);
            node.entry = static_cast<int>(parsed.entries.size());
            parsed.entries.push_back(std::move(entry));
        }
        parsed.nodes.push_back(std::move(node));
    }
    return parsed;
}

std::vector<int> main_chain(const ParsedFile& parsed) {
    std::unordered_map<std::string, std::size_t> index;
    for (std::size_t i = 0; i < parsed.nodes.size(); ++i) index[parsed.nodes[i].uuid] = i;
    int leaf = -1;
    for (int i = static_cast<int>(parsed.nodes.size()) - 1; i >= 0; --i) {
        const auto& n = parsed.nodes[static_cast<std::size_t>(i)];
        if (n.entry >= 0 && !n.sidechain) {
            leaf = i;
            break;
        }
    }
    std::vector<int> chain;
    if (leaf < 0) return chain;
    std::unordered_set<std::string> visited;
    std::size_t cur = static_cast<std::size_t>(leaf);
    while (true) {
        const auto& n = parsed.nodes[cur];
        if (!visited.insert(n.uuid).second) break;
        if (n.entry >= 0 && !n.sidechain) chain.push_back(n.entry);
        std::string next = n.parent;
        if (next.empty() || !index.count(next)) next = n.logical_parent;
        if (next.empty()) break;
        const auto it = index.find(next);
        if (it == index.end()) break;
        cur = it->second;
    }
    std::reverse(chain.begin(), chain.end());
    return chain;
}

std::string tool_result_text(const json& block) {
    std::string text = block_text(block.contains("content") ? block["content"] : json());
    if (block.value("is_error", false) && text.rfind("Error", 0) != 0) text = "Error: " + text;
    return text;
}

} // namespace

ConvertedSession convert_claude_session_file(const std::string& path) {
    ConvertedSession out;
    const ParsedFile parsed = parse_claude_file(path);
    const std::vector<int> chain = main_chain(parsed);

    ChatMessage assistant;
    std::string assistant_id;
    bool has_assistant = false;
    auto flush_assistant = [&has_assistant, &assistant, &out, &assistant_id]() {
        if (!has_assistant) return;
        if (!assistant.content.empty() || (assistant.tool_calls.is_array() && !assistant.tool_calls.empty())) {
            out.messages.push_back(std::move(assistant));
        }
        assistant = ChatMessage{};
        assistant_id.clear();
        has_assistant = false;
    };

    for (const int index : chain) {
        const Entry& entry = parsed.entries[static_cast<std::size_t>(index)];
        if (entry.skip) continue;
        const json& content = entry.message.contains("content") ? entry.message["content"] : json();
        if (entry.type == "assistant") {
            const std::string message_id = entry.message.value("id", std::string{});
            if (has_assistant && (message_id.empty() || message_id != assistant_id)) flush_assistant();
            if (!has_assistant) {
                assistant.role = "assistant";
                assistant.timestamp = entry.timestamp;
                assistant.tool_calls = json::array();
                assistant_id = message_id;
                has_assistant = true;
            }
            if (!content.is_array()) {
                if (content.is_string() && !content.get<std::string>().empty()) {
                    if (!assistant.content.empty()) assistant.content += "\n\n";
                    assistant.content += content.get<std::string>();
                }
                continue;
            }
            for (const auto& block : content) {
                if (!block.is_object()) continue;
                const std::string type = block.value("type", std::string{});
                if (type == "text") {
                    const std::string text = block.value("text", std::string{});
                    if (text.empty()) continue;
                    if (!assistant.content.empty()) assistant.content += "\n\n";
                    assistant.content += text;
                } else if (type == "tool_use") {
                    const std::string id = block.value("id", std::string{});
                    if (id.empty()) continue;
                    assistant.tool_calls.push_back(json{
                        {"id", id},
                        {"type", "function"},
                        {"function", {
                            {"name", block.value("name", std::string{"tool"})},
                            {"arguments", block.contains("input") ? block["input"].dump() : std::string("{}")},
                        }},
                    });
                }
                // thinking / server_tool_use 等块不迁:换了模型之后没有意义。
            }
            continue;
        }

        // user
        flush_assistant();
        std::vector<ChatMessage> results;
        std::string text;
        if (content.is_string()) {
            text = clean_user_text(content.get<std::string>());
        } else if (content.is_array()) {
            std::string joined;
            for (const auto& block : content) {
                if (!block.is_object()) continue;
                const std::string type = block.value("type", std::string{});
                if (type == "tool_result") {
                    ChatMessage tool;
                    tool.role = "tool";
                    tool.tool_call_id = block.value("tool_use_id", std::string{});
                    tool.content = tool_result_text(block);
                    tool.timestamp = entry.timestamp;
                    results.push_back(std::move(tool));
                } else if (type == "text") {
                    const std::string piece = clean_user_text(block.value("text", std::string{}));
                    if (piece.empty()) continue;
                    if (!joined.empty()) joined += "\n";
                    joined += piece;
                } else if (type == "image") {
                    if (!joined.empty()) joined += "\n";
                    joined += kImagePlaceholder;
                }
            }
            text = joined;
        }
        for (auto& r : results) out.messages.push_back(std::move(r));
        if (!text.empty()) {
            ChatMessage user;
            user.role = "user";
            user.content = text;
            user.timestamp = entry.timestamp;
            out.messages.push_back(std::move(user));
        }
    }
    flush_assistant();

    if (!parsed.custom_title.empty()) out.title = parsed.custom_title;
    else if (!parsed.ai_title.empty()) out.title = parsed.ai_title;
    else if (!parsed.summary.empty()) out.title = parsed.summary;
    return out;
}

namespace {

struct ClaudeHead {
    std::string cwd;
    std::string first_text;
    std::int64_t created_ms = 0;
};

// 只读文件开头一段:找工作目录、第一条用户输入和开始时间。
ClaudeHead read_head(const fs::path& file) {
    ClaudeHead head;
    std::ifstream in(file, std::ios::binary);
    if (!in.is_open()) return head;
    std::string line;
    std::size_t budget = 16u * 1024u * 1024u;
    while (budget > 0 && std::getline(in, line)) {
        budget = line.size() >= budget ? 0 : budget - line.size();
        if (!wanted_leading_type(leading_type(line))) continue;
        json j;
        try {
            j = json::parse(line);
        } catch (const std::exception&) {
            continue;
        }
        if (!j.is_object()) continue;
        if (head.cwd.empty()) {
            if (j.contains("cwd") && j["cwd"].is_string()) head.cwd = j["cwd"].get<std::string>();
            else if (j.contains("relocatedCwd") && j["relocatedCwd"].is_string()) {
                head.cwd = j["relocatedCwd"].get<std::string>();
            }
        }
        if (head.created_ms == 0 && j.contains("timestamp") && j["timestamp"].is_string()) {
            head.created_ms = ms_from_iso8601(j["timestamp"].get<std::string>());
        }
        if (head.first_text.empty() && j.value("type", std::string{}) == "user" &&
            !j.value("isMeta", false) && !j.value("isSidechain", false) && j.contains("message")) {
            const json& content = j["message"].contains("content") ? j["message"]["content"] : json();
            std::string text;
            if (content.is_string()) text = clean_user_text(content.get<std::string>());
            else if (content.is_array()) {
                for (const auto& block : content) {
                    if (block.is_object() && block.value("type", std::string{}) == "text") {
                        text = clean_user_text(block.value("text", std::string{}));
                        if (!text.empty()) break;
                    }
                }
            }
            head.first_text = text;
        }
        if (!head.cwd.empty() && !head.first_text.empty() && head.created_ms > 0) break;
    }
    return head;
}

// 标题记录会反复追加,读文件末尾一段取最后一条。
std::string read_tail_title(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in.is_open()) return {};
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    const std::streamoff window = 512 * 1024;
    in.seekg(size > window ? size - window : 0);
    std::string tail((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string custom;
    std::string ai;
    std::size_t pos = 0;
    while (pos < tail.size()) {
        auto end = tail.find('\n', pos);
        if (end == std::string::npos) end = tail.size();
        const std::string line = tail.substr(pos, end - pos);
        pos = end + 1;
        // 键的顺序不固定,按子串找再解析。
        if (line.find("\"custom-title\"") == std::string::npos &&
            line.find("\"ai-title\"") == std::string::npos) {
            continue;
        }
        try {
            const json j = json::parse(line);
            const std::string type = j.value("type", std::string{});
            if (type == "custom-title") custom = j.value("customTitle", custom);
            else if (type == "ai-title") ai = j.value("aiTitle", ai);
        } catch (const std::exception&) {
        }
    }
    return !custom.empty() ? custom : ai;
}

} // namespace

void scan_claude_sessions(const MigrationEnvironment& env, MigrationScan& scan) {
    const fs::path root = path_from_utf8(env.claude_home) / "projects";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return;
    const SessionLedger ledger = SessionLedger::load(env);
    for (const auto& project : fs::directory_iterator(root, ec)) {
        if (ec) break;
        std::error_code e;
        if (!project.is_directory(e)) continue;
        for (const auto& entry : fs::directory_iterator(project.path(), e)) {
            if (e) break;
            std::error_code fe;
            if (!entry.is_regular_file(fe)) continue;
            if (path_to_utf8(entry.path().extension()) != ".jsonl") continue;
            const std::string id = path_to_utf8(entry.path().stem());
            if (id.rfind("agent-", 0) == 0) continue;  // 旧版子代理记录
            ClaudeHead head;
            std::string title;
            try {
                head = read_head(entry.path());
                title = read_tail_title(entry.path());
            } catch (const std::exception& ex) {
                scan.warnings.push_back("claude session " + id + ": " + ex.what());
                continue;
            }
            if (head.first_text.empty()) continue;      // 没有用户输入的空会话
            MigrationItem item;
            item.kind = "session";
            item.id = "session:" + id;
            item.name = truncate_title(!title.empty() ? title : head.first_text);
            item.cwd = strip_extended_prefix(head.cwd);
            item.detail = display_path(item.cwd, env.home);
            item.updated_ms = file_mtime_ms(entry.path());
            item.payload = {
                {"source", kSourceClaude},
                {"source_id", id},
                {"path", path_to_utf8(entry.path())},
                {"title", title},
                {"created_ms", head.created_ms},
                {"updated_ms", item.updated_ms},
            };
            if (ledger.imported(kSourceClaude, id)) {
                item.status = "imported";
            } else if (item.cwd.empty()) {
                item.status = "unavailable";
                item.reason = "no_folder";
            } else if (!directory_exists(item.cwd)) {
                item.status = "unavailable";
                item.reason = "folder_missing";
            }
            scan.items.push_back(std::move(item));
        }
    }
}

} // namespace acecode::migration

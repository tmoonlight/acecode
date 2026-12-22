#include "session_turn_index.hpp"

#include "inter_agent_message.hpp"
#include "jsonl_scanner.hpp"
#include "llm/message_predicates.hpp"
#include "session_file_reader.hpp"
#include "session_history_page.hpp"
#include "session_load_metrics.hpp"
#include "session_serializer.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <utility>

namespace acecode {

namespace {

// 预览在界面上最多显示 120 / 240 个字,这里按中文 3 字节留够。
constexpr std::size_t kQuestionPreviewBytes = 400;
constexpr std::size_t kAnswerPreviewBytes = 760;
// 折行只看正文开头这么多字节:单条消息可以有几十 MB。
constexpr std::size_t kPreviewScanBytes = 8192;
constexpr std::size_t kMaxCachedScans = 32;
constexpr std::size_t kPrefixBytes = 4096;

bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

std::string one_line_preview(const std::string& text, std::size_t max_bytes) {
    const auto first = std::find_if_not(text.begin(), text.end(), is_space);
    std::string out;
    const auto begin = static_cast<std::size_t>(first - text.begin());
    const std::size_t end = (std::min)(text.size(), begin + kPreviewScanBytes);
    bool gap = false;
    for (std::size_t i = begin; i < end && out.size() <= max_bytes; ++i) {
        if (is_space(text[i])) {
            gap = true;
            continue;
        }
        if (gap) out.push_back(' ');
        gap = false;
        out.push_back(text[i]);
    }
    trim_trailing_partial_utf8(out);
    return truncate_utf8_prefix(out, max_bytes);
}

// 只有 user / assistant 两种记录有用。记录一律由 serialize_message 写成紧凑 JSON;
// 正文里引用的同样文字带转义引号,不会误中,误中也只是多解析一行。
bool line_may_matter(const std::string& line) {
    return line.find("\"role\":\"user\"") != std::string::npos ||
           line.find("\"role\":\"assistant\"") != std::string::npos;
}

std::string task_complete_summary(const ChatMessage& message) {
    if (!message.tool_calls.is_array()) return {};
    for (const auto& call : message.tool_calls) {
        if (!call.is_object()) continue;
        const auto function = call.find("function");
        if (function == call.end() || !function->is_object()) continue;
        const auto name = function->find("name");
        if (name == function->end() || !name->is_string() || *name != "task_complete") continue;
        const auto arguments = function->find("arguments");
        if (arguments == function->end() || !arguments->is_string()) continue;
        const auto parsed = nlohmann::json::parse(arguments->get_ref<const std::string&>(), nullptr, false);
        if (!parsed.is_object()) continue;
        for (const char* key : {"summary", "recap"}) {
            const auto value = parsed.find(key);
            if (value != parsed.end() && value->is_string()) {
                auto preview = one_line_preview(value->get_ref<const std::string&>(), kAnswerPreviewBytes);
                if (!preview.empty()) return preview;
            }
        }
    }
    return {};
}

std::string question_preview(const ChatMessage& message) {
    if (message.metadata.is_object()) {
        const auto display = message.metadata.find("display_text");
        if (display != message.metadata.end() && display->is_string()) {
            auto preview = one_line_preview(display->get_ref<const std::string&>(), kQuestionPreviewBytes);
            if (!preview.empty()) return preview;
        }
    }
    return one_line_preview(message.content, kQuestionPreviewBytes);
}

} // namespace

bool is_session_turn_question(const ChatMessage& message) {
    if (message.role != "user" || message.is_meta) return false;
    if (!is_visible_paged_history_message(message)) return false;
    if (mesh::is_inter_agent_message(message)) return false;
    return !is_background_task_message(message);
}

void SessionTurnIndex::consume(Scan& scan, const ChatMessage& message, std::uint64_t position) {
    if (is_session_turn_question(message)) {
        scan.turns.push_back({position, message.uuid, question_preview(message), {}});
        scan.last_answer_is_summary = false;
        return;
    }
    if (message.role != "assistant" || message.is_meta || scan.turns.empty()) return;
    auto& answer = scan.turns.back().answer;
    if (auto summary = task_complete_summary(message); !summary.empty()) {
        answer = std::move(summary);
        scan.last_answer_is_summary = true;
    } else if (!scan.last_answer_is_summary) {
        auto text = one_line_preview(message.content, kAnswerPreviewBytes);
        if (!text.empty()) answer = std::move(text);
    }
}

void SessionTurnIndex::advance(Scan& scan, const std::string& jsonl_path) {
    SessionFileReader reader(jsonl_path);
    if (!reader.valid()) {
        scan = Scan{};
        return;
    }
    // 编辑消息、压缩回退会换掉整个文件:身份或文件头变了就从头读。
    bool resume = !scan.identity.empty() && scan.identity == reader.identity() &&
                  reader.size() >= scan.offset;
    if (resume && !scan.prefix.empty()) {
        resume = reader.read(0, scan.prefix.size()) == scan.prefix;
    }
    if (!resume) {
        scan = Scan{};
        scan.identity = reader.identity();
    }
    if (scan.prefix.size() < kPrefixBytes) scan.prefix = reader.prefix();

    JsonlScanner scanner(reader, false, scan.offset);
    while (auto record = scanner.next()) {
        // 写入方还没写完这一行:留到下次。
        if (!record->terminated) break;
        scan.offset = record->end;
        if (!line_may_matter(record->text)) continue;
        const auto parsed = nlohmann::json::parse(record->text, nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object()) continue;
        consume(scan, deserialize_message_json(parsed), record->offset);
    }
}

SessionTurnsResult SessionTurnIndex::query(const std::string& jsonl_path, std::size_t limit) {
    SessionTurnsResult result;
    if (jsonl_path.empty() || limit == 0) return result;
    SessionLoadTimer timer("turn_index");

    Scan scan;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = scans_.find(jsonl_path);
        if (it != scans_.end()) scan = it->second;
    }
    // 读盘在锁外:同一会话的并发查询各读各的,结果一致,后写回的覆盖先写回的。
    try {
        advance(scan, jsonl_path);
    } catch (const std::exception& error) {
        LOG_WARN(std::string("[turns] scan failed, will rescan: ") + error.what());
        scan = Scan{};
    }

    result.total = scan.turns.size();
    result.covered = scan.offset;
    const std::size_t skipped = scan.turns.size() > limit ? scan.turns.size() - limit : 0;
    result.turns.assign(scan.turns.begin() + static_cast<std::ptrdiff_t>(skipped), scan.turns.end());

    std::lock_guard<std::mutex> lock(mu_);
    if (scan.identity.empty()) {
        scans_.erase(jsonl_path);
        return result;
    }
    scan.used = ++tick_;
    scans_[jsonl_path] = std::move(scan);
    if (scans_.size() > kMaxCachedScans) {
        const auto oldest = std::min_element(scans_.begin(), scans_.end(),
            [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
        scans_.erase(oldest);
    }
    return result;
}

} // namespace acecode

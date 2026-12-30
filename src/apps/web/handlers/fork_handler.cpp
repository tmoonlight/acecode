#include "fork_handler.hpp"

#include "agent/event_payload/message_payload.hpp"

#include <algorithm>
#include <cctype>
#include <unordered_set>
#include <utility>

namespace acecode::web {

namespace {

// 截断到至多 max_codepoints 个 Unicode codepoint,超出加 `…`。
// 简易 UTF-8 解码:lead byte 决定 sequence length(1/2/3/4)。
std::string truncate_utf8(const std::string& s, std::size_t max_codepoints) {
    std::size_t cp_count = 0;
    std::size_t i = 0;
    while (i < s.size()) {
        if (cp_count >= max_codepoints) break;
        unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t step;
        if      ((c & 0x80) == 0x00) step = 1;
        else if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        else                          step = 1;  // 不合法字节按 1 字节算
        if (i + step > s.size()) break;
        i += step;
        ++cp_count;
    }
    if (i >= s.size()) return s;
    return s.substr(0, i) + "\xE2\x80\xA6";  // ellipsis U+2026
}

bool is_blank(const std::string& s) {
    for (unsigned char c : s) {
        if (!std::isspace(c)) return false;
    }
    return true;
}

std::string strip_existing_fork_prefix(const std::string& title) {
    constexpr const char* kPrefix = "分叉";
    constexpr std::size_t kPrefixLen = 6; // UTF-8 bytes for "分叉".
    if (title.rfind(kPrefix, 0) != 0) return title;

    std::size_t i = kPrefixLen;
    std::size_t first_digit = i;
    while (i < title.size() && title[i] >= '0' && title[i] <= '9') {
        ++i;
    }
    if (i == first_digit || i >= title.size() || title[i] != ':') {
        return title;
    }
    return title.substr(i + 1);
}

// 位置里两条用户消息之间的下标区间 [first, second)。任何一条在记录里找不到,
// 或两条顺序反了,都说明页面和记录对不上,返回空。
std::optional<std::pair<std::size_t, std::size_t>> user_message_range(
    const std::vector<ChatMessage>& messages,
    const ForkMessagePosition& position) {
    std::size_t begin = 0;
    std::size_t end = messages.size();
    bool after_found = position.after_user_message_id.empty();
    bool before_found = position.before_user_message_id.empty();
    for (std::size_t i = 0; i < messages.size(); ++i) {
        const auto& msg = messages[i];
        if (msg.role != "user" || msg.uuid.empty()) continue;
        if (!after_found && msg.uuid == position.after_user_message_id) {
            begin = i + 1;
            after_found = true;
        } else if (!before_found && msg.uuid == position.before_user_message_id) {
            end = i;
            before_found = true;
        }
    }
    if (!after_found || !before_found || begin > end) return std::nullopt;
    return std::make_pair(begin, end);
}

} // namespace

std::string compute_fork_title(const SessionMeta& source_meta,
                                const std::vector<SessionMeta>& sibling_metas,
                                const std::string& explicit_title) {
    // 显式 title:全空白视作未提供,走自动命名。
    if (!explicit_title.empty() && !is_blank(explicit_title)) {
        return explicit_title;
    }

    // sibling 计数:同 forked_from == source.id
    int sibling_count = 0;
    for (const auto& m : sibling_metas) {
        if (!m.forked_from.empty() && m.forked_from == source_meta.id) {
            ++sibling_count;
        }
    }

    // source title 选择:title > summary > 空(此时 source_text 留空,
    // 标题就是 `分叉N:`)
    std::string source_text = source_meta.title;
    if (source_text.empty()) source_text = source_meta.summary;
    source_text = strip_existing_fork_prefix(source_text);

    constexpr std::size_t kMaxSourceCodepoints = 50;
    std::string truncated = truncate_utf8(source_text, kMaxSourceCodepoints);

    std::unordered_set<std::string> existing_titles;
    existing_titles.reserve(sibling_metas.size());
    for (const auto& m : sibling_metas) {
        if (!m.title.empty()) existing_titles.insert(m.title);
    }

    int n = sibling_count + 1;
    while (existing_titles.count("分叉" + std::to_string(n) + ":" + truncated)) {
        ++n;
    }
    return "分叉" + std::to_string(n) + ":" + truncated;
}

ForkMessageLookup locate_fork_message(
    const std::vector<ChatMessage>& messages,
    const std::string& message_id,
    const std::optional<ForkMessagePosition>& position) {
    if (message_id.empty()) return {};
    const auto matches = [&messages, &message_id](std::size_t i) {
        return !messages[i].is_meta && compute_message_id(messages[i]) == message_id;
    };

    if (!position) {
        for (std::size_t i = messages.size(); i-- > 0;) {
            if (matches(i)) return {i, false};
        }
        return {};
    }

    if (const auto range = user_message_range(messages, *position)) {
        std::optional<std::size_t> found;
        std::size_t seen = 0;
        for (std::size_t i = range->second; i-- > range->first;) {
            if (!matches(i)) continue;
            found = i;
            if (seen++ == position->same_id_after) break;
        }
        if (found) return {found, false};
    }

    // 位置对不上:整份记录里只有一条是这个 id 就没有歧义,照样可以分叉。
    ForkMessageLookup lookup;
    for (std::size_t i = 0; i < messages.size(); ++i) {
        if (!matches(i)) continue;
        if (lookup.index) return {std::nullopt, true};
        lookup.index = i;
    }
    return lookup;
}

} // namespace acecode::web

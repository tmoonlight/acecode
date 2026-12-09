#include "rc_session_navigation.hpp"

#include <algorithm>

namespace acecode::rc {
namespace {

bool is_utf8_continuation(unsigned char c) {
    return (c & 0xC0) == 0x80;
}

std::size_t utf8_codepoint_end(const std::string& text, std::size_t pos) {
    if (pos >= text.size()) return text.size();
    const unsigned char lead = static_cast<unsigned char>(text[pos]);
    std::size_t width = 1;
    if ((lead & 0xE0) == 0xC0) width = 2;
    else if ((lead & 0xF0) == 0xE0) width = 3;
    else if ((lead & 0xF8) == 0xF0) width = 4;
    return (std::min)(text.size(), pos + width);
}

} // namespace

void sort_rc_session_targets(std::vector<RcSessionTarget>& targets,
                             bool prefer_content_matches) {
    std::sort(targets.begin(), targets.end(), [prefer_content_matches](
        const RcSessionTarget& left, const RcSessionTarget& right) {
        if (prefer_content_matches &&
            left.content_match_score != right.content_match_score) {
            return left.content_match_score > right.content_match_score;
        }
        if (left.updated_at != right.updated_at) return left.updated_at > right.updated_at;
        if (left.session_id != right.session_id) return left.session_id < right.session_id;
        if (left.workspace_hash != right.workspace_hash) {
            return left.workspace_hash < right.workspace_hash;
        }
        return left.cwd < right.cwd;
    });
}

std::vector<std::string> chunk_rc_session_output(const std::string& text,
                                                  std::size_t max_bytes) {
    if (text.empty() || max_bytes == 0 || text.size() <= max_bytes) return {text};
    std::vector<std::string> chunks;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = (std::min)(text.size(), pos + max_bytes);
        if (end < text.size()) {
            const std::size_t newline = text.rfind('\n', end);
            if (newline != std::string::npos && newline > pos) {
                end = newline;
            } else {
                while (end > pos &&
                       is_utf8_continuation(static_cast<unsigned char>(text[end]))) {
                    --end;
                }
            }
        }
        if (end == pos) end = utf8_codepoint_end(text, pos);
        chunks.push_back(text.substr(pos, end - pos));
        pos = end;
        if (pos < text.size() && text[pos] == '\n') ++pos;
    }
    return chunks;
}

std::optional<RcSessionTarget> select_rc_session_snapshot(
    const std::vector<RcSessionTarget>& snapshot,
    std::size_t one_based_index) {
    if (one_based_index == 0 || one_based_index > snapshot.size()) return std::nullopt;
    return snapshot[one_based_index - 1];
}

} // namespace acecode::rc

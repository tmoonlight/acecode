#pragma once

// 消息通道切换 / 引用会话用到的会话目录条目与两个小工具:排序、按 UTF-8 边界分段。

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace acecode::rc {

// A complete, secret-free target description. Numbered selections retain this
// value instead of resolving an id again against a freshly sorted catalog.
struct RcSessionTarget {
    std::string session_id;
    std::string workspace_hash;
    std::string cwd;
    std::string title;
    std::string summary;
    std::string workspace_label;
    std::string updated_at;
    bool no_workspace = false;
    bool active = false;
    int content_match_score = 0;
};

// Sorts deterministicly: content score (search only), newest update, then
// stable identity fields. The input may contain both disk and active entries.
void sort_rc_session_targets(std::vector<RcSessionTarget>& targets,
                             bool prefer_content_matches = false);

// Chunks are UTF-8 boundary safe. If max_bytes is artificially smaller than
// one codepoint, that whole codepoint is returned as one over-limit chunk.
std::vector<std::string> chunk_rc_session_output(const std::string& text,
                                                  std::size_t max_bytes = 3000);

std::optional<RcSessionTarget> select_rc_session_snapshot(
    const std::vector<RcSessionTarget>& snapshot,
    std::size_t one_based_index);

} // namespace acecode::rc

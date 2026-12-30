#pragma once

// POST /api/sessions/:id/fork 的纯函数 helper(命名规则 + 消息查找)。
// 真正调用 SessionManager / SessionRegistry 的胶水在 server.cpp 注册的
// route handler 里;这里只放无副作用的字符串/容器逻辑,方便单测。
//
// 命名规则(spec session-fork "Auto-generated fork titles"):
//   - 客户端没传 title:`分叉<N>:<source_title>`
//   - N = 同 forked_from == source_id 的 sibling 数 + 1
//   - source_title 取 source_meta.title;空时降级到 source_meta.summary
//   - 长度超 50 codepoints(UTF-8 字符)截断 + `…`

#include "session/session_storage.hpp"
#include "llm/llm_provider.hpp"

#include <optional>
#include <string>
#include <vector>

namespace acecode::web {

// 算 fork 出来的新 session 的默认标题。caller 拿到 source 当前 meta + 同
// project_dir 下所有 sibling meta(SessionStorage::list_sessions 返回的全集)。
// 调用方提供 explicit_title 时直接返回(空字符串/全空白则忽略,走自动)。
std::string compute_fork_title(const SessionMeta& source_meta,
                                const std::vector<SessionMeta>& sibling_metas,
                                const std::string& explicit_title);

// 被点击的消息在对话里的位置。只有用户消息和错误的 id 是唯一的 uuid;助手回复与
// 工具结果的 id 是「角色 + 正文」的哈希,正文相同就是同一个 id —— task_complete 的
// 结果是固定的一句回执,一个会话里每一轮「总结」的 id 都相同。只凭 id 会落到更早的那条。
struct ForkMessagePosition {
    // 被点击的行之前 / 之后最近一条用户消息的 uuid;空 = 那一侧没有。
    std::string after_user_message_id;
    std::string before_user_message_id;
    // 这两条用户消息之间,被点击的行后面还有几条相同 id 的消息。
    std::size_t same_id_after = 0;
};

struct ForkMessageLookup {
    std::optional<std::size_t> index;
    // 有好几条相同 id 的消息,而位置和记录对不上:宁可报错,也不猜一条。
    bool ambiguous = false;
};

// 找到被点击的那条消息。id 通过 web::compute_message_id 算,空 id 视作找不到,
// 界面上不显示的 is_meta 记录不算。没带位置时取最后一条(离用户正在看的末尾最近)。
ForkMessageLookup locate_fork_message(
    const std::vector<ChatMessage>& messages,
    const std::string& message_id,
    const std::optional<ForkMessagePosition>& position);

} // namespace acecode::web

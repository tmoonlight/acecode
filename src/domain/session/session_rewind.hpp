#pragma once

#include "llm/llm_provider.hpp"
#include "todo_state.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace acecode {

struct RewindTarget {
    size_t message_index = 0;
    std::string message_uuid;
    std::string preview;
    bool has_stable_uuid = false;
};

// Assign identity fields needed by /rewind. No-op for non-user messages and
// for messages that already carry ids from a resumed session.
void ensure_user_message_identity(ChatMessage& msg);

// True only for user-authored turns that make sense as rewind boundaries.
bool is_rewind_selectable_user_message(const ChatMessage& msg);

// File checkpoint meta messages are persisted in JSONL but should not render as
// normal chat rows and should not be considered conversation content.
bool is_file_checkpoint_message(const ChatMessage& msg);

std::vector<RewindTarget> collect_rewind_targets(const std::vector<ChatMessage>& messages);

std::vector<ChatMessage> retained_prefix_before_index(
    const std::vector<ChatMessage>& messages,
    size_t target_index);

// Index of the last message that a fork should keep when the user forks at
// `target_index`, or nullopt when nothing before the target should be kept.
//
// Scanning skips records that are not part of the conversation (meta messages,
// file checkpoints, turn timing, turn net diff) because keeping one as the last
// line of a forked session would expose diagnostics as if they were chat.
//
// It also refuses to stop on an assistant message that declares tool calls:
// the matching tool results always follow the call, so stopping there would
// leave a dangling call that providers reject. Stopping on a tool result is
// safe because the pair stays intact.
//
// `target_index` must be a valid index into `messages`.
// 整段分叉(「在分叉会话中发送」):复制整个会话,保留到最后一条完整的对话消息。
// 与 resolve_fork_anchor_index 同样跳过非对话记录、不停在声明了工具调用的 assistant
// 上,所以回合进行中分叉时,还没有结果的工具调用不会带进新会话。
std::vector<ChatMessage> whole_fork_prefix(const std::vector<ChatMessage>& messages);

std::optional<size_t> resolve_fork_anchor_index(
    const std::vector<ChatMessage>& messages,
    size_t target_index);

// Plain text of a user prompt that a fork response hands back for composer
// refill. Prefers `content`; when it is empty the text may live only in
// structured `content_parts` (multimodal input), so text parts are joined
// with newlines. Non-text parts (images, files) are not refilled.
std::string fork_restored_prompt_text(const ChatMessage& msg);

// 「编辑并重发」的目标:最后一条用户亲发的消息。隐藏上下文、跨 agent 信封、后台任务
// 通知、工具代发的消息都跳过;最后一条是 `!命令` 时没有可编辑的目标。
std::optional<size_t> last_editable_user_message_index(const std::vector<ChatMessage>& messages);

// 只在 [first_removed, end) 里出现过的后台任务 id(后台命令的任务 id、子代理的会话 id)。
// 保留下来的记录里也提到的不算:那些任务是更早的对话启动的。
std::vector<std::string> background_task_ids_started_after(
    const std::vector<ChatMessage>& messages,
    size_t first_removed);

// 从 first_removed 起的记录被移除后,待办列表应当回到的样子:保留部分里最后一次待办
// 工具结果给出的完整列表(没有就是空列表)。被移除的部分没动过待办时返回 nullopt。
std::optional<std::vector<TodoItem>> todos_after_removal(
    const std::vector<ChatMessage>& messages,
    size_t first_removed);

std::string rewind_prefill_text(const ChatMessage& msg);

std::string rewind_preview_text(const ChatMessage& msg, size_t max_bytes = 80);

} // namespace acecode

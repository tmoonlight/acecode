#include <gtest/gtest.h>

#include "llm/llm_provider.hpp"
#include "session/session_rewind.hpp"
#include "session/turn_net_diff.hpp"
#include "session/turn_timing.hpp"
#include "session/turn_usage.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <utility>
#include <vector>

using acecode::ChatMessage;
using acecode::collect_rewind_targets;
using acecode::ensure_user_message_identity;
using acecode::fork_restored_prompt_text;
using acecode::is_rewind_selectable_user_message;
using acecode::retained_prefix_before_index;
using acecode::resolve_fork_anchor_index;
using acecode::rewind_prefill_text;

namespace {

ChatMessage user(std::string content) {
    ChatMessage msg;
    msg.role = "user";
    msg.content = std::move(content);
    return msg;
}

} // namespace

TEST(SessionRewind, AssignsIdentityToUserMessagesOnly) {
    ChatMessage msg = user("hello");
    ensure_user_message_identity(msg);

    EXPECT_FALSE(msg.uuid.empty());
    EXPECT_FALSE(msg.timestamp.empty());

    ChatMessage assistant;
    assistant.role = "assistant";
    assistant.content = "hi";
    ensure_user_message_identity(assistant);
    EXPECT_TRUE(assistant.uuid.empty());
    EXPECT_TRUE(assistant.timestamp.empty());
}

TEST(SessionRewind, SelectableUserMessagesExcludeSyntheticTurns) {
    ChatMessage normal = user("fix the parser");
    EXPECT_TRUE(is_rewind_selectable_user_message(normal));

    ChatMessage meta = user("meta");
    meta.is_meta = true;
    EXPECT_FALSE(is_rewind_selectable_user_message(meta));

    ChatMessage compact = user("summary");
    compact.is_compact_summary = true;
    EXPECT_FALSE(is_rewind_selectable_user_message(compact));

    EXPECT_FALSE(is_rewind_selectable_user_message(user("!git status")));
    EXPECT_FALSE(is_rewind_selectable_user_message(user("<bash-input>ls</bash-input>")));
    EXPECT_FALSE(is_rewind_selectable_user_message(user("<task-notification>done</task-notification>")));
    EXPECT_FALSE(is_rewind_selectable_user_message(user("")));
}

TEST(SessionRewind, LegacyMessagesRemainSelectableWithoutCodeAnchor) {
    std::vector<ChatMessage> messages;
    messages.push_back(user("legacy prompt"));
    messages.push_back(user("stable prompt"));
    messages.back().uuid = "u2";

    auto targets = collect_rewind_targets(messages);

    ASSERT_EQ(targets.size(), 2u);
    EXPECT_EQ(targets[0].message_index, 0u);
    EXPECT_FALSE(targets[0].has_stable_uuid);
    EXPECT_EQ(targets[1].message_index, 1u);
    EXPECT_TRUE(targets[1].has_stable_uuid);
    EXPECT_EQ(targets[1].message_uuid, "u2");
}

TEST(SessionRewind, RetainedPrefixStopsBeforeTarget) {
    std::vector<ChatMessage> messages;
    messages.push_back(user("one"));
    ChatMessage assistant;
    assistant.role = "assistant";
    assistant.content = "answer";
    messages.push_back(assistant);
    messages.push_back(user("two"));

    auto prefix = retained_prefix_before_index(messages, 2);

    ASSERT_EQ(prefix.size(), 2u);
    EXPECT_EQ(prefix[0].content, "one");
    EXPECT_EQ(prefix[1].role, "assistant");
    EXPECT_EQ(rewind_prefill_text(messages[2]), "two");
}

TEST(SessionRewind, TargetsAndPrefixAcrossToolMetaCompactAndShellPairs) {
    std::vector<ChatMessage> messages;
    messages.push_back(user("first"));
    messages.back().uuid = "u1";

    ChatMessage assistant;
    assistant.role = "assistant";
    assistant.content = "";
    assistant.tool_calls = nlohmann::json::array();
    messages.push_back(assistant);

    ChatMessage tool;
    tool.role = "tool";
    tool.content = "tool output";
    messages.push_back(tool);

    ChatMessage checkpoint;
    checkpoint.role = "system";
    checkpoint.is_meta = true;
    checkpoint.subtype = "file_checkpoint";
    messages.push_back(checkpoint);

    messages.push_back(user("!ls"));
    ChatMessage shell_result;
    shell_result.role = "tool_result";
    shell_result.content = "shell output";
    messages.push_back(shell_result);

    ChatMessage compact = user("compact summary");
    compact.is_compact_summary = true;
    messages.push_back(compact);

    messages.push_back(user("second"));
    messages.back().uuid = "u2";

    auto targets = collect_rewind_targets(messages);
    ASSERT_EQ(targets.size(), 2u);
    EXPECT_EQ(targets[0].message_uuid, "u1");
    EXPECT_EQ(targets[1].message_uuid, "u2");

    auto prefix = retained_prefix_before_index(messages, targets[1].message_index);
    ASSERT_EQ(prefix.size(), 7u);
    EXPECT_EQ(prefix[0].content, "first");
    EXPECT_EQ(prefix[3].subtype, "file_checkpoint");
    EXPECT_EQ(prefix[4].content, "!ls");
    EXPECT_TRUE(prefix[6].is_compact_summary);
}

namespace {

ChatMessage assistant(std::string content) {
    ChatMessage msg;
    msg.role = "assistant";
    msg.content = std::move(content);
    return msg;
}

ChatMessage tool_result(std::string content) {
    ChatMessage msg;
    msg.role = "tool";
    msg.content = std::move(content);
    return msg;
}

ChatMessage assistant_with_call() {
    ChatMessage msg = assistant("");
    msg.tool_calls = nlohmann::json::array();
    msg.tool_calls.push_back(nlohmann::json{{"id", "call-1"}});
    return msg;
}

ChatMessage checkpoint_record() {
    ChatMessage msg;
    msg.role = "system";
    msg.is_meta = true;
    msg.subtype = "file_checkpoint";
    return msg;
}

ChatMessage timing_record() {
    acecode::TurnTimingRecord timing;
    timing.user_message_uuid = "u1";
    timing.duration_ms = 10;
    timing.status = "completed";
    return acecode::make_turn_timing_message(timing, "2026-09-08T00:00:00Z");
}

ChatMessage net_diff_record() {
    acecode::TurnNetDiffRecord diff;
    diff.user_message_uuid = "u1";
    return acecode::make_turn_net_diff_message(diff, "2026-09-08T00:00:00Z");
}

} // namespace

// 场景:回复进行中按 Ctrl+Alt+Enter「在分叉会话中发送」,复制整个会话。此时最后一条
// 是正在执行、还没有结果的工具调用,后面还跟着一条计时记录。
// 期望:整段前缀保留到最后一条完整的对话消息(上一个工具结果),不带非对话记录,
// 也不把没有结果的调用带进新会话(provider 会拒收悬空的工具调用)。
TEST(SessionRewindForkAnchor, WholeForkKeepsEverythingUpToTheLastCompleteMessage) {
    std::vector<ChatMessage> messages;
    messages.push_back(user("first"));
    messages.push_back(assistant_with_call());
    messages.push_back(tool_result("done"));
    messages.push_back(assistant_with_call());
    messages.push_back(timing_record());

    const auto prefix = acecode::whole_fork_prefix(messages);
    ASSERT_EQ(prefix.size(), 3u);
    EXPECT_EQ(prefix.back().content, "done");

    std::vector<ChatMessage> settled;
    settled.push_back(user("first"));
    settled.push_back(assistant("reply"));
    EXPECT_EQ(acecode::whole_fork_prefix(settled).size(), 2u);
    EXPECT_TRUE(acecode::whole_fork_prefix({}).empty());
}

TEST(SessionRewindForkAnchor, StopsAtTheAssistantReplyBeforeThePrompt) {
    std::vector<ChatMessage> messages;
    messages.push_back(user("first"));
    messages.push_back(assistant("summary"));
    messages.push_back(checkpoint_record());
    messages.push_back(user("second"));

    // 分叉点 index 3 是 user 提示词:跳过 file_checkpoint,停在 assistant 总结。
    const auto anchor = resolve_fork_anchor_index(messages, 3);
    ASSERT_TRUE(anchor.has_value());
    EXPECT_EQ(*anchor, 1u);
}

TEST(SessionRewindForkAnchor, SkipsTurnTimingAndNetDiffRecords) {
    std::vector<ChatMessage> messages;
    messages.push_back(user("first"));
    messages.push_back(assistant("summary"));
    messages.push_back(timing_record());
    messages.push_back(net_diff_record());
    messages.push_back(user("second"));

    ASSERT_TRUE(acecode::is_turn_timing_message(messages[2]));
    ASSERT_TRUE(acecode::is_turn_net_diff_message(messages[3]));

    const auto anchor = resolve_fork_anchor_index(messages, 4);
    ASSERT_TRUE(anchor.has_value());
    EXPECT_EQ(*anchor, 1u);
}

// 场景:后台任务叫醒的回合结束后落了一条单独的用量记录,用户接着提问,再从这条提问分叉。
// 期望:和计时记录一样跳过它,停在模型的回复上;否则分叉出的会话末尾会显示一行内部记录。
TEST(SessionRewindForkAnchor, SkipsStandaloneTurnUsageRecord) {
    acecode::TurnUsageSummary usage;
    usage.turn_id = "wake";
    usage.usage.total_tokens = 10;
    std::vector<ChatMessage> messages;
    messages.push_back(user("first"));
    messages.push_back(assistant("summary"));
    messages.push_back(acecode::make_turn_usage_message(usage, "2026-12-25T00:00:00Z"));
    messages.push_back(user("second"));

    ASSERT_TRUE(acecode::is_turn_usage_message(messages[2]));
    const auto anchor = resolve_fork_anchor_index(messages, 3);
    ASSERT_TRUE(anchor.has_value());
    EXPECT_EQ(*anchor, 1u);
}

TEST(SessionRewindForkAnchor, HasNoAnchorWhenThePromptIsTheFirstMessage) {
    std::vector<ChatMessage> messages;
    messages.push_back(user("only prompt"));
    messages.push_back(assistant("reply"));

    // 第一条消息之前无内容可留,分叉结果为空会话。
    EXPECT_FALSE(resolve_fork_anchor_index(messages, 0).has_value());
}

TEST(SessionRewindForkAnchor, KeepsTheEarlierOfConsecutivePrompts) {
    std::vector<ChatMessage> messages;
    messages.push_back(user("first"));
    messages.push_back(user("second"));
    messages.push_back(user("third"));

    // 连续输入时只丢掉被点击的那条,前面的提问保留。
    const auto anchor = resolve_fork_anchor_index(messages, 2);
    ASSERT_TRUE(anchor.has_value());
    EXPECT_EQ(*anchor, 1u);
}

TEST(SessionRewindForkAnchor, StopsAtToolResultSoTheCallStaysAnswered) {
    std::vector<ChatMessage> messages;
    messages.push_back(assistant_with_call());
    messages.push_back(tool_result("output"));
    messages.push_back(user("stop"));

    // tool 结果排在调用之后,停在结果处保留了完整配对;
    // 若跳过结果去停在 assistant 上会留下悬空 tool_call。
    const auto anchor = resolve_fork_anchor_index(messages, 2);
    ASSERT_TRUE(anchor.has_value());
    EXPECT_EQ(*anchor, 1u);
}

TEST(SessionRewindForkAnchor, SkipsAssistantWithUnansweredToolCalls) {
    std::vector<ChatMessage> messages;
    messages.push_back(assistant("safe reply"));
    messages.push_back(assistant_with_call());
    messages.push_back(user("stop"));

    // 该 assistant 的 tool 结果不存在,继续往前退,避免分叉出悬空调用。
    const auto anchor = resolve_fork_anchor_index(messages, 2);
    ASSERT_TRUE(anchor.has_value());
    EXPECT_EQ(*anchor, 0u);
}

TEST(SessionRewindForkAnchor, ReturnsNoAnchorForOutOfRangeTarget) {
    std::vector<ChatMessage> messages;
    messages.push_back(user("first"));

    EXPECT_FALSE(resolve_fork_anchor_index(messages, 1).has_value());
}

TEST(SessionRewindForkRestoredPrompt, PrefersContentWhenNonEmpty) {
    ChatMessage msg = user("plain prompt");
    msg.content_parts = nlohmann::json::array({
        nlohmann::json{{"type", "text"}, {"text", "structured"}},
    });

    // content 非空时直接使用,不看 content_parts。
    EXPECT_EQ(fork_restored_prompt_text(msg), "plain prompt");
}

TEST(SessionRewindForkRestoredPrompt, JoinsTextPartsWhenContentIsEmpty) {
    ChatMessage msg = user("");
    msg.content_parts = nlohmann::json::array({
        nlohmann::json{{"type", "text"}, {"text", "line one"}},
        nlohmann::json{{"type", "image"}, {"source", "x.png"}},
        nlohmann::json{{"type", "text"}, {"text", "line two"}},
    });

    // 文本只存于 content_parts 时拼接纯文本,附件跳过。
    EXPECT_EQ(fork_restored_prompt_text(msg), "line one\nline two");
}

TEST(SessionRewindForkRestoredPrompt, EmptyForAttachmentOnlyParts) {
    ChatMessage msg = user("");
    msg.content_parts = nlohmann::json::array({
        nlohmann::json{{"type", "image"}, {"source", "x.png"}},
    });

    // 只有附件没有文本时返回空串,前端因此跳过回填。
    EXPECT_EQ(fork_restored_prompt_text(msg), "");
}

namespace {

ChatMessage with_uuid(std::string content, std::string uuid) {
    ChatMessage msg = user(std::move(content));
    msg.uuid = std::move(uuid);
    return msg;
}

ChatMessage tool_result(std::string call_id, std::string content, nlohmann::json metadata = nlohmann::json::object()) {
    ChatMessage msg;
    msg.role = "tool";
    msg.tool_call_id = std::move(call_id);
    msg.content = std::move(content);
    msg.metadata = std::move(metadata);
    return msg;
}

ChatMessage todo_call(const std::string& call_id) {
    ChatMessage msg;
    msg.role = "assistant";
    msg.tool_calls = nlohmann::json::array({{{"id", call_id}, {"type", "function"},
        {"function", {{"name", "TodoWrite"}, {"arguments", "{}"}}}}});
    return msg;
}

ChatMessage todo_result(const std::string& call_id, const std::string& content) {
    return tool_result(call_id, nlohmann::json{{"todos", nlohmann::json::array(
        {{{"id", "1"}, {"content", content}, {"status", "pending"}}})}}.dump());
}

} // namespace

// 场景:用户发完消息后,后台任务通知、隐藏的目标上下文也以 user 角色落盘。
// 期望:编辑目标仍是用户亲发的那条;最后一条是 `!命令` 或没有稳定 id 时不可编辑。
TEST(SessionEditMessage, TargetIsTheLastMessageTheUserWrote) {
    std::vector<ChatMessage> messages{with_uuid("first", "u1"), with_uuid("second", "u2")};
    ChatMessage notice = with_uuid("command finished", "bg");
    notice.metadata = {{"background_task", {{"id", "bg_1"}, {"event", "finished"}}}};
    ChatMessage hidden = with_uuid("goal context", "goal");
    hidden.metadata = {{"hidden_goal_context", true}};
    messages.push_back(notice);
    messages.push_back(hidden);
    ASSERT_EQ(acecode::last_editable_user_message_index(messages), std::optional<size_t>(1));

    messages.push_back(with_uuid("!git status", "shell"));
    ChatMessage output;
    output.role = "tool_result";
    messages.push_back(output);
    EXPECT_FALSE(acecode::last_editable_user_message_index(messages));

    EXPECT_FALSE(acecode::last_editable_user_message_index({user("legacy message without id")}));
    EXPECT_FALSE(acecode::last_editable_user_message_index({}));
}

// 场景:前一轮启动了后台服务和子代理 A;要移除的这一轮又启动了一个后台命令和子代理 B,
// 还等了一次子代理 A(等待的结果里同样带 A 的会话 id)。
// 期望:只列出这一轮启动的两个,更早启动的不受影响。
TEST(SessionEditMessage, OnlyTasksStartedByTheRemovedPartAreListed) {
    const nlohmann::json early{{"background_task_id", "bg_early"}, {"background_origin", "requested"}};
    const nlohmann::json late{{"background_task_id", "bg_late"}, {"background_origin", "timeout"}};
    // stop_background_task 的结果也带任务 id,但没有 background_origin,不算启动。
    const nlohmann::json stopped{{"background_task_id", "bg_stopped"}};
    const std::vector<ChatMessage> messages{
        with_uuid("first", "u1"),
        tool_result("c1", "", early),
        tool_result("c2", "", {{"subagent_session_id", "agent-a"}}),
        with_uuid("second", "u2"),
        tool_result("c3", "", late),
        tool_result("c4", "", {{"subagent_session_id", "agent-a"}}),
        tool_result("c5", "", {{"subagent_session_id", "agent-b"}}),
        tool_result("c6", "", stopped),
    };
    EXPECT_EQ(acecode::background_task_ids_started_after(messages, 3),
              (std::vector<std::string>{"bg_late", "agent-b"}));
    EXPECT_TRUE(acecode::background_task_ids_started_after(messages, messages.size()).empty());
}

// 场景:被移除的部分改过 / 没改过待办,以及保留部分里最后一次待办调用是失败的。
// 期望:改过 → 回到保留部分最后一次成功写入的列表(没有就清空);没改过 → 不动。
TEST(SessionEditMessage, TodosReturnToTheLastListTheKeptPartWrote) {
    std::vector<ChatMessage> messages{
        with_uuid("first", "u1"),
        todo_call("t1"), todo_result("t1", "kept plan"),
        todo_call("t2"), tool_result("t2", "[Error] invalid JSON"),
        with_uuid("second", "u2"),
    };
    EXPECT_FALSE(acecode::todos_after_removal(messages, 5));

    messages.push_back(todo_call("t3"));
    messages.push_back(todo_result("t3", "removed plan"));
    const auto todos = acecode::todos_after_removal(messages, 5);
    ASSERT_TRUE(todos);
    ASSERT_EQ(todos->size(), 1u);
    EXPECT_EQ(todos->at(0).content, "kept plan");

    const auto emptied = acecode::todos_after_removal(messages, 0);
    ASSERT_TRUE(emptied);
    EXPECT_TRUE(emptied->empty());
}

#include <gtest/gtest.h>
#include "agent/request/api_request_builder.hpp"
#include "agent/request/prompt_context_cache.hpp"
#include "skills/skill_activation.hpp"
#include "session/compact_checkpoint.hpp"
#include "session/request_context_record.hpp"
#include "session/session_serializer.hpp"
#include "skills/skill_registry.hpp"

#include <filesystem>
#include <fstream>
#include <memory>

TEST(PromptContextCache, CwdChangePreservesSkillAndSessionPins) {
    // cwd 失效只针对 Git;相同内容键下重采的动态文本仍钉住原字节。
    acecode::agent::PromptContextCache cache;
    EXPECT_EQ(cache.skills({"skill-first", "skill-key", ""}), "skill-first");
    EXPECT_EQ(cache.session({"session-first", "session-key", ""}), "session-first");
    cache.reset_on_cwd_change();
    EXPECT_EQ(cache.skills({"skill-new", "skill-key", ""}), "skill-first");
    EXPECT_EQ(cache.session({"session-new", "session-key", ""}), "session-first");
    EXPECT_EQ(cache.session({"session-new", "next-key", ""}), "session-new");
}

TEST(ApiRequestBuilder, MainAndCompactionUseIdenticalStaticPrefixAndCapturedInputs) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    acecode::agent::RequestContextOptions options;
    options.cwd = testing::TempDir();
    options.git_config.emplace();
    options.git_config->enabled = false;
    options.project_config.emplace();
    options.project_config->enabled = false;
    options.memory_config.emplace();
    options.memory_config->enabled = false;
    options.loop_active = true;
    options.loop_context = "fixed loop rule";
    const auto compact = builder.initial_context(options);
    acecode::ChatMessage user;
    user.role = "user";
    user.content = "request";
    auto inputs = builder.capture(options, {user}, false);
    options.loop_context = "changed after capture";
    inputs.hook_context = "hook snapshot";
    const auto request = builder.build(std::move(inputs));
    ASSERT_FALSE(compact.empty());
    ASSERT_FALSE(request.messages_with_system.empty());
    EXPECT_EQ(request.messages_with_system.front().content, compact.front().content);
    EXPECT_NE(request.messages_with_system.front().content.find("fixed loop rule"), std::string::npos);
    EXPECT_EQ(request.messages_with_system.front().content.find("changed after capture"), std::string::npos);
}

TEST(ApiRequestBuilder, DeferredSkillToolsStaySessionLocalAndRespectPolicyAfterReload) {
    acecode::ToolExecutor tools;
    acecode::ToolImpl tool;
    tool.definition.name = "create_scheduled_task";
    tool.activation_skill = "scheduled-task";
    ASSERT_TRUE(tools.register_tool(tool));
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    acecode::agent::RequestContextOptions options;
    options.cwd = testing::TempDir();
    options.git_config.emplace();
    options.git_config->enabled = false;
    options.project_config.emplace();
    options.project_config->enabled = false;
    EXPECT_TRUE(builder.capture(options, {}, false).tool_defs.empty());
    EXPECT_EQ(tools.get_registered_tools().size(), 1u);

    acecode::ToolResult loaded{"skill instructions", true};
    loaded.metadata[acecode::kLoadedSkillsMetadata] = {"scheduled-task"};
    auto message = acecode::ToolExecutor::format_tool_result("load-skill", loaded);
    EXPECT_EQ(builder.capture(options, {message}, false).tool_defs.size(), 1u);
    EXPECT_EQ(builder.capture(options, {message}, false).builtin_tool_defs.size(), 1u);
    // A shared registry does not activate another session or a compacted history.
    EXPECT_TRUE(builder.capture(options, {}, false).tool_defs.empty());
    EXPECT_TRUE(tools.get_model_tool_definitions().empty());
    EXPECT_EQ(builder.capture(options, {message}, false).tool_defs.size(), 1u);

    message.metadata["tool_success"] = false;
    EXPECT_TRUE(builder.capture(options, {message}, false).tool_defs.empty());
    // Explicit Skill expansion uses a user-message load record.
    message.role = "user";
    EXPECT_EQ(builder.capture(options, {message}, false).tool_defs.size(), 1u);
    options.tool_policy.builtin_tools = std::unordered_set<std::string>{};
    EXPECT_TRUE(builder.capture(options, {message}, false).tool_defs.empty());
}

// 触发场景:create_scheduled_task 带 activation_skill + activation_hint 注册,
// 会话里装着 scheduled-task 技能,但还没加载它(工具表里看不到该工具)。
// 期望:每次请求的技能索引都单列门控工具和触发说明,模型据此先加载技能;
// 工具被会话策略隐藏(定时任务执行会话 / 专家收走)时,这一节同步消失,
// 且 skills_catalog_key 跟着变化,不会复用旧提示。
TEST(ApiRequestBuilder, SkillIndexAdvertisesGatedToolUntilPolicyHidesIt) {
    namespace fs = std::filesystem;
    const fs::path root = fs::path(testing::TempDir()) / "acecode-gated-tool-index";
    fs::remove_all(root);
    fs::create_directories(root / "scheduled-task");
    {
        std::ofstream skill(root / "scheduled-task" / "SKILL.md", std::ios::binary);
        skill << "---\nname: scheduled-task\ndescription: Create scheduled tasks\n---\n\n# body\n";
    }
    auto registry = std::make_shared<acecode::SkillRegistry>();
    registry->set_scan_roots({root});
    registry->scan();

    acecode::ToolExecutor tools;
    acecode::ToolImpl gated;
    gated.definition.name = "create_scheduled_task";
    gated.activation_skill = "scheduled-task";
    gated.activation_hint = "run later or repeatedly (每天 / 建立定时任务)";
    ASSERT_TRUE(tools.register_tool(gated));
    acecode::ToolImpl skill_view;
    skill_view.definition.name = "skill_view";
    ASSERT_TRUE(tools.register_tool(skill_view));

    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    acecode::agent::RequestContextOptions options;
    options.cwd = testing::TempDir();
    options.git_config.emplace();
    options.git_config->enabled = false;
    options.project_config.emplace();
    options.project_config->enabled = false;
    options.skills = registry;

    const auto visible = builder.capture(options, {}, false);
    EXPECT_NE(visible.skills.content.find(
        "- `create_scheduled_task` (load skill `scheduled-task`): run later or repeatedly"),
        std::string::npos);
    for (const auto& def : visible.tool_defs) EXPECT_NE(def.name, "create_scheduled_task");

    options.tool_policy.hidden_builtin_tools.emplace("create_scheduled_task", "hidden");
    const auto hidden = builder.capture(options, {}, false);
    EXPECT_EQ(hidden.skills.content.find("Skill-gated"), std::string::npos);
    EXPECT_NE(hidden.skills_catalog_key, visible.skills_catalog_key);
    fs::remove_all(root);
}

namespace {
acecode::ChatMessage message(const std::string& role, const std::string& text) {
    acecode::ChatMessage result;
    result.role = role;
    result.content = text;
    return result;
}

void expect_prefix(const std::vector<acecode::ChatMessage>& before,
                   const std::vector<acecode::ChatMessage>& after) {
    ASSERT_GE(after.size(), before.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_EQ(acecode::serialize_message_json(before[i]),
                  acecode::serialize_message_json(after[i])) << "message " << i;
    }
}

acecode::agent::RequestBuildInputs context_inputs() {
    acecode::agent::RequestBuildInputs inputs;
    inputs.system_prompt = "fixed system";
    inputs.skills = {"frozen skills", "skills-v1", ""};
    inputs.session = {"project rules v1", "session-v1", ""};
    inputs.history = {message("user", "first request")};
    return inputs;
}

void commit(acecode::agent::RequestBuildInputs& inputs,
            const acecode::agent::ApiRequestBundle& request) {
    inputs.history.insert(inputs.history.end(), request.context_records.begin(), request.context_records.end());
    inputs.hook_context.clear();
}
}

TEST(ApiRequestBuilder, PrefixSurvivesNewTurnsSkillActivityAndReload) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    auto inputs = context_inputs();
    const auto first = builder.build(inputs);
    ASSERT_EQ(first.context_records.size(), 1u);
    EXPECT_TRUE(acecode::is_request_context_snapshot(first.context_records.front()));
    commit(inputs, first);
    inputs.history.push_back(message("assistant", "answer"));
    inputs.history.push_back(message("user", "second request"));
    inputs.skills = {"changed by another session", "skills-v2", ""};
    const auto second = builder.build(inputs);
    expect_prefix(first.messages_with_system, second.messages_with_system);
    EXPECT_TRUE(second.context_records.empty());

    // Reload actual serialized records into a new builder/cache.
    for (auto& item : inputs.history) {
        item = acecode::deserialize_message_json(acecode::serialize_message_json(item));
    }
    inputs.history = acecode::reconstruct_effective_model_history(inputs.history);
    acecode::agent::PromptContextCache reloaded_cache;
    acecode::agent::ApiRequestBuilder reloaded(tools, reloaded_cache);
    const auto resumed = reloaded.build(inputs);
    expect_prefix(second.messages_with_system, resumed.messages_with_system);
    EXPECT_EQ(second.messages_with_system.size(), resumed.messages_with_system.size());
    EXPECT_TRUE(resumed.context_records.empty());
}

TEST(ApiRequestBuilder, UpdatesAndHooksAppendOnceAndNeverDisappear) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    auto inputs = context_inputs();
    inputs.plan_context = "plan active";
    inputs.execution_context = "read-only sandbox";
    inputs.hook_context = "hook says preserve this fact";
    const auto first = builder.build(inputs);
    ASSERT_EQ(first.context_records.size(), 2u);
    commit(inputs, first);
    inputs.history.push_back(message("assistant", "answer"));
    inputs.history.push_back(message("user", "continue"));
    inputs.session = {"project rules v2", "session-v2", ""};
    inputs.plan_context.clear();
    inputs.execution_context = "workspace-write sandbox";
    const auto updated = builder.build(inputs);
    expect_prefix(first.messages_with_system, updated.messages_with_system);
    ASSERT_EQ(updated.context_records.size(), 1u);
    const auto& update = updated.context_records.front();
    EXPECT_NE(update.content.find("project rules v2"), std::string::npos);
    EXPECT_NE(update.content.find("no longer active"), std::string::npos);
    EXPECT_NE(update.content.find("workspace-write"), std::string::npos);
    commit(inputs, updated);
    const auto repeated = builder.build(inputs);
    expect_prefix(updated.messages_with_system, repeated.messages_with_system);
    EXPECT_TRUE(repeated.context_records.empty());
}

// 场景:会话先在别的模式下发过请求,用户随后切到自动模式（试验）,再切回去
// (openspec add-auto-review-mode,规格「模式提示只在打开时注入」)。
// 期望:
//   - 没进过该模式时,请求里没有任何与它有关的内容,状态里也没有这个键;
//   - 切入后的下一次请求追加一条上下文更新,带出模式说明,此前的前缀逐字节不变;
//   - 模式不变时不重复追加;
//   - 切出后追加一条「不再生效」,之后也不再重复。
TEST(ApiRequestBuilder, AutoReviewGuidanceAppearsOnlyWhileTheModeIsOn) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    auto inputs = context_inputs();
    const auto first = builder.build(inputs);
    ASSERT_EQ(first.context_records.size(), 1u);
    EXPECT_EQ(first.context_records.front().content.find("auto_review"), std::string::npos);
    EXPECT_FALSE(first.context_records.front().metadata["context_state"].contains("auto_review"));
    commit(inputs, first);

    inputs.history.push_back(message("assistant", "answer"));
    inputs.history.push_back(message("user", "second request"));
    inputs.auto_review_context = "AUTO-REVIEW-GUIDANCE";
    const auto on = builder.build(inputs);
    expect_prefix(first.messages_with_system, on.messages_with_system);
    ASSERT_EQ(on.context_records.size(), 1u);
    EXPECT_NE(on.context_records.front().content.find("<auto_review>\nAUTO-REVIEW-GUIDANCE\n</auto_review>"),
              std::string::npos);
    commit(inputs, on);

    const auto steady = builder.build(inputs);
    expect_prefix(on.messages_with_system, steady.messages_with_system);
    EXPECT_TRUE(steady.context_records.empty());

    inputs.history.push_back(message("assistant", "done"));
    inputs.history.push_back(message("user", "third request"));
    inputs.auto_review_context.clear();
    const auto off = builder.build(inputs);
    expect_prefix(steady.messages_with_system, off.messages_with_system);
    ASSERT_EQ(off.context_records.size(), 1u);
    const auto& withdrawn = off.context_records.front().content;
    EXPECT_NE(withdrawn.find("<auto_review>\nThis section is no longer active.\n</auto_review>"),
              std::string::npos);
    EXPECT_EQ(withdrawn.find("AUTO-REVIEW-GUIDANCE"), std::string::npos);
    commit(inputs, off);

    const auto after = builder.build(inputs);
    expect_prefix(off.messages_with_system, after.messages_with_system);
    EXPECT_TRUE(after.context_records.empty());
}

// 场景:会话一开始就处于自动模式（试验）(新建会话时默认模式就是它)。
// 期望:模式说明直接出现在首条上下文快照里,不需要额外的更新记录。
TEST(ApiRequestBuilder, AutoReviewGuidanceIsPartOfTheInitialSnapshot) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    auto inputs = context_inputs();
    inputs.auto_review_context = "AUTO-REVIEW-GUIDANCE";
    const auto first = builder.build(inputs);
    ASSERT_EQ(first.context_records.size(), 1u);
    EXPECT_NE(first.context_records.front().content.find("AUTO-REVIEW-GUIDANCE"), std::string::npos);
    commit(inputs, first);
    EXPECT_TRUE(builder.build(inputs).context_records.empty());
}

// 回归:本变更之前创建的会话,快照的状态里根本没有 auto_review 这个键。
// 触发:恢复这样的会话(一直不在该模式)并继续对话。
// 期望:不产生任何上下文更新,请求与以前逐字节相同。
// bug 表现(修复前的比较逻辑把「缺键」当作变化):恢复后的第一次请求会凭空多出
// 一条「auto_review 不再生效」,既是噪声,又让已缓存的前缀白白失效一次。
TEST(ApiRequestBuilder, SessionsThatNeverUsedAutoReviewGetNoContextUpdate) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    auto inputs = context_inputs();
    const auto first = builder.build(inputs);
    ASSERT_EQ(first.context_records.size(), 1u);
    // 旧快照的状态恰好是这四个键,没有 auto_review。
    const auto& state = first.context_records.front().metadata["context_state"];
    EXPECT_EQ(state.size(), 4u);
    commit(inputs, first);

    // 落盘再读回,换一个全新的构造器与缓存,模拟重启后恢复。
    for (auto& item : inputs.history) {
        item = acecode::deserialize_message_json(acecode::serialize_message_json(item));
    }
    inputs.history.push_back(message("assistant", "answer"));
    inputs.history.push_back(message("user", "after resume"));
    acecode::agent::PromptContextCache resumed_cache;
    acecode::agent::ApiRequestBuilder resumed(tools, resumed_cache);
    const auto next = resumed.build(inputs);
    expect_prefix(first.messages_with_system, next.messages_with_system);
    EXPECT_TRUE(next.context_records.empty());
    for (const auto& item : next.messages_with_system) {
        EXPECT_EQ(item.content.find("auto_review"), std::string::npos);
    }
}

TEST(ApiRequestBuilder, TodoWriteDoesNotReplaceEarlierChecklist) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    auto inputs = context_inputs();
    inputs.todos = {{"one", "first task", "pending"}};
    const auto first = builder.build(inputs);
    commit(inputs, first);
    auto call = message("assistant", "");
    call.tool_calls = nlohmann::json::array({{{"id", "todo1"}, {"type", "function"},
        {"function", {{"name", "TodoWrite"}, {"arguments", "{}"}}}}});
    inputs.history.push_back(call);
    auto result = message("tool", "first task completed");
    result.tool_call_id = "todo1";
    inputs.history.push_back(result);
    inputs.todos.front().status = "completed";
    const auto next = builder.build(inputs);
    expect_prefix(first.messages_with_system, next.messages_with_system);
    EXPECT_TRUE(next.context_records.empty());
    EXPECT_EQ(next.messages_with_system.back().content, "first task completed");
}

TEST(ApiRequestBuilder, FreshWindowRestoresChecklistBeforeFinalSummary) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    acecode::agent::RequestContextOptions options;
    options.git_config.emplace();
    options.git_config->enabled = false;
    options.project_config.emplace();
    options.project_config->enabled = false;
    options.todos = {{"task", "restored task", "in_progress"}};
    auto summary = message("user", "summary");
    summary.is_compact_summary = true;
    std::vector<acecode::ChatMessage> replacement{summary};
    const auto snapshot = builder.fresh_window_snapshot(options, replacement);
    ASSERT_TRUE(snapshot);
    replacement.insert(replacement.begin(), *snapshot);
    const auto first = builder.compaction_request(options, replacement);
    ASSERT_FALSE(first.messages_with_system.empty());
    EXPECT_TRUE(first.context_records.empty());
    EXPECT_EQ(first.messages_with_system.back().content, "summary");
    EXPECT_NE(replacement.front().content.find("restored task"), std::string::npos);
    options.todos.front().status = "completed";
    const auto next = builder.compaction_request(options, replacement);
    expect_prefix(first.messages_with_system, next.messages_with_system);
    EXPECT_TRUE(next.context_records.empty());
}

TEST(ApiRequestBuilder, PermissionChangeLeavesStaticSystemPromptIdentical) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    acecode::agent::RequestContextOptions options;
    options.sandbox.description = "read-only";
    const auto initial = builder.static_system_prompt(options);
    options.sandbox.description = "workspace-write";
    EXPECT_EQ(initial, builder.static_system_prompt(options));
}

TEST(ApiRequestBuilder, SessionCacheKeySurvivesRebuildAndRemainsPerRequest) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    acecode::agent::RequestContextOptions options;
    options.git_config.emplace();
    options.git_config->enabled = false;
    options.project_config.emplace();
    options.project_config->enabled = false;
    options.memory_session_key = "saved-session-a";
    const auto first = builder.build(builder.capture(options, {}, false));
    options.memory_session_key = "saved-session-b";
    const auto other = builder.build(builder.capture(options, {}, false));
    EXPECT_EQ(first.request_options.prompt_cache_key, "saved-session-a");
    EXPECT_EQ(other.request_options.prompt_cache_key, "saved-session-b");
    acecode::agent::PromptContextCache next_cache;
    acecode::agent::ApiRequestBuilder next_builder(tools, next_cache);
    options.memory_session_key = "saved-session-a";
    const auto resumed = next_builder.compaction_request(options, first.context_records);
    EXPECT_EQ(first.request_options.prompt_cache_key, resumed.request_options.prompt_cache_key);
}

TEST(ApiRequestBuilder, OperatorPromptReplacesOldSystemAndLocalContext) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    acecode::agent::RequestContextOptions options;
    options.system_prompt_override = "Answer briefly";
    options.loop_active = true;
    options.loop_context = "UNRELATED LOOP";
    options.cwd = "UNRELATED WORKSPACE";
    acecode::ChatMessage old_system, question;
    old_system.role = "system";
    old_system.content = "OLD ROLE";
    question.role = "user";
    question.content = "Hello";
    for (const bool emergency : {true, false}) {
        auto built = builder.build(builder.capture(options, {old_system, question}, emergency));
        ASSERT_EQ(built.messages_with_system.size(), 2u);
        EXPECT_EQ(built.messages_with_system[0].content, "Answer briefly");
        EXPECT_EQ(built.messages_with_system[1].content, "Hello");
    }
    EXPECT_EQ(builder.initial_context(options).size(), 1u);
    EXPECT_FALSE(builder.fresh_window_snapshot(options, {question}));
    auto compact = builder.compaction_request(options, {old_system, question});
    ASSERT_EQ(compact.messages_with_system.size(), 2u);
    EXPECT_EQ(compact.messages_with_system[0].content, "Answer briefly");
}

// 场景:请求上下文里带当天日期(按需分节 date),会话跨过午夜。
// 期望:首个快照就带日期;同一天里不再产生更新;跨天只追加一条只含新日期的更新,
// 之前发出去的请求前缀逐字节不变。
// 回归:8 月为稳定缓存前缀把日期从静态 system prompt 删掉后,请求里任何地方都没有
// 日期,模型只能猜今天是几号(网页搜索写错年份、「下周」算错)。
TEST(ApiRequestBuilder, DateSectionUpdatesOnceWhenTheDayChanges) {
    acecode::ToolExecutor tools;
    acecode::agent::PromptContextCache cache;
    acecode::agent::ApiRequestBuilder builder(tools, cache);
    auto inputs = context_inputs();
    inputs.date_context = "Today's date: 2026-12-11 (Friday, UTC+08:00)";
    const auto first = builder.build(inputs);
    ASSERT_EQ(first.context_records.size(), 1u);
    EXPECT_NE(first.context_records.front().content.find(
                  "<date>\nToday's date: 2026-12-11 (Friday, UTC+08:00)\n</date>"),
              std::string::npos);
    commit(inputs, first);

    inputs.history.push_back(message("assistant", "answer"));
    inputs.history.push_back(message("user", "same day"));
    const auto same_day = builder.build(inputs);
    expect_prefix(first.messages_with_system, same_day.messages_with_system);
    EXPECT_TRUE(same_day.context_records.empty());

    inputs.history.push_back(message("assistant", "answer"));
    inputs.history.push_back(message("user", "after midnight"));
    inputs.date_context = "Today's date: 2026-12-12 (Saturday, UTC+08:00)";
    const auto next_day = builder.build(inputs);
    expect_prefix(same_day.messages_with_system, next_day.messages_with_system);
    ASSERT_EQ(next_day.context_records.size(), 1u);
    const auto& update = next_day.context_records.front();
    EXPECT_NE(update.content.find("2026-12-12"), std::string::npos);
    // 只有日期这一节变了,其余分节不重发。
    EXPECT_EQ(update.metadata["context_state"].size(), 1u);
    EXPECT_TRUE(update.metadata["context_state"].contains("date"));
}

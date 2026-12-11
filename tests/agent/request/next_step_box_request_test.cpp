// 覆盖设置 > 常规 > 对话「任务结束时询问下一步」(web_ui.next_step_box)的模型侧:
//   1. 开着(默认)时请求里没有任何与它有关的内容
//   2. 关掉后追加一节说明,系统提示与工具定义不变,已发出的前缀逐字节不变
//   3. 再打开时收回这一节
//   4. task_complete 不可用的会话不加说明;「工具重写」改名后说明里用改名后的名字
// 页面上画不画框的判定在 web/src/lib/nextStepBox.test.js。

#include <gtest/gtest.h>

#include "test_support/agent_loop/characterization_fixture.hpp"
#include "agent/request/request_context.hpp"
#include "llm/tool_protocol_names.hpp"
#include "tool/task_complete_tool.hpp"

#include <atomic>
#include <memory>

namespace {
using namespace acecode_test::characterization;

acecode::PromptConfigProvider switchable_prompt_config(std::shared_ptr<std::atomic<bool>> enabled) {
    return [enabled] {
        acecode::SessionPromptConfig config;
        config.next_step_box = enabled->load();
        return config;
    };
}

int messages_with(const std::vector<acecode::ChatMessage>& messages, const std::string& needle) {
    int count = 0;
    for (const auto& item : messages) count += item.content.find(needle) != std::string::npos ? 1 : 0;
    return count;
}

void run_turn(Harness& harness, const std::string& text) {
    harness.provider->push_text("finished");
    ASSERT_TRUE(harness.perform([loop = harness.loop.get(), text] { loop->submit(text); }));
}
} // namespace

// 场景:同一个会话里依次发三条消息,第二条之前关掉开关,第三条之前再打开。
// 期望:第一次请求没有这一节;第二次恰好多出一条说明;第三次恰好多出一条「不再生效」。
// 三次请求的系统提示与工具定义逐字节相同,后一次请求以前一次的全部消息开头(不打穿缓存前缀)。
TEST(NextStepBoxRequest, GuidanceFollowsTheSwitchWithoutTouchingThePrefix) {
    Isolation isolation;
    auto enabled = std::make_shared<std::atomic<bool>>(true);
    Harness harness(isolation, "next-step", {}, true, switchable_prompt_config(enabled));
    ASSERT_TRUE(harness.tools.register_tool(acecode::create_task_complete_tool()));

    run_turn(harness, "first");
    enabled->store(false);
    run_turn(harness, "second");
    enabled->store(true);
    run_turn(harness, "third");

    const auto on = harness.provider->messages_for_turn(0);
    const auto off = harness.provider->messages_for_turn(1);
    const auto again = harness.provider->messages_for_turn(2);
    const std::string guidance = acecode::agent::detail::build_next_step_box_off_context_prompt();
    const std::string withdrawn = "<next_step>\nThis section is no longer active.\n</next_step>";
    EXPECT_EQ(messages_with(on, "next_step"), 0);
    EXPECT_EQ(messages_with(off, guidance), 1);
    EXPECT_EQ(messages_with(off, withdrawn), 0);
    EXPECT_EQ(messages_with(again, withdrawn), 1);

    for (const auto& [before, after] : {std::make_pair(on, off), std::make_pair(off, again)}) {
        ASSERT_LT(before.size(), after.size());
        for (std::size_t i = 0; i < before.size(); ++i) {
            EXPECT_EQ(before[i].role, after[i].role) << i;
            EXPECT_EQ(before[i].content, after[i].content) << i;
        }
    }
    const auto first_tools = harness.provider->tools_for_turn(0);
    const auto off_tools = harness.provider->tools_for_turn(1);
    ASSERT_EQ(first_tools.size(), off_tools.size());
    for (std::size_t i = 0; i < first_tools.size(); ++i) {
        EXPECT_EQ(first_tools[i].description, off_tools[i].description);
        EXPECT_EQ(first_tools[i].parameters, off_tools[i].parameters);
    }
}

// 场景:开关关着,但会话的工具表里没有 task_complete(专家策略裁掉或没注册)。
// 期望:不加说明,不能让模型去调一个不存在的工具。
TEST(NextStepBoxRequest, NoGuidanceWithoutTheTaskCompleteTool) {
    Isolation isolation;
    Harness harness(isolation, "next-step-no-tool", {}, true,
                    switchable_prompt_config(std::make_shared<std::atomic<bool>>(false)));
    run_turn(harness, "first");
    EXPECT_EQ(messages_with(harness.provider->messages_for_turn(0), "next_step"), 0);
}

// 场景:「工具重写」把 task_complete 发布成别的名字。
// 期望:说明里用模型实际看到的名字,不出现原生名。
TEST(NextStepBoxRequest, GuidanceUsesTheModelFacingToolName) {
    acecode::ScopedModelToolNameMappings mappings{{"task_complete", "finish_turn"}};
    const auto text = acecode::agent::detail::build_next_step_box_off_context_prompt();
    EXPECT_NE(text.find("`finish_turn`"), std::string::npos);
    EXPECT_EQ(text.find("task_complete"), std::string::npos);
}

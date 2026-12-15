#include <gtest/gtest.h>

#include "config/config.hpp"
#include "experts/expert_registry.hpp"
#include "prompt/system_prompt.hpp"

namespace {

acecode::ExpertDefinition make_team() {
    acecode::ExpertDefinition expert;
    expert.id = "delivery-team";
    expert.version = "1.2.0";
    expert.type = acecode::ExpertType::Team;
    expert.display_name = "Delivery Team";
    expert.description = "Ship a verified change.";
    expert.references_existing_experts = true;
    expert.lead_expert_id = "planner";
    expert.member_expert_ids = {"tester"};
    expert.lead_agent_id = "planner";
    expert.agents = {
        {"planner", "Planner", "Coordinator",
         "Plan the work and verify the result.", {}, {}},
        {"tester", "Tester", "QA", "Test the assigned change thoroughly.", {}},
    };
    expert.member_agent_ids = {"tester"};
    return expert;
}

} // namespace

TEST(ExpertContextPrompt, TeamLeadReceivesDeclaredDelegationContract) {
    auto expert = make_team();
    auto block = acecode::build_expert_context_prompt(&expert);
    EXPECT_NE(block.content.find("Delivery Team"), std::string::npos);
    EXPECT_NE(block.content.find("Team purpose: Ship a verified change."),
              std::string::npos);
    EXPECT_NE(block.content.find("selected experts"), std::string::npos);
    // 回归:旧文案写成 spawn_subagent(expert_member="<id>", ...) 伪函数调用,
    // GLM 会把整段表达式照抄成工具名;现在用文字说明参数名。
    EXPECT_NE(block.content.find("call `spawn_subagent` with its `expert_member` argument"),
              std::string::npos);
    EXPECT_EQ(block.content.find("spawn_subagent(expert_member"), std::string::npos);
    EXPECT_NE(block.content.find("tester: Tester - QA"), std::string::npos);
    EXPECT_NE(block.content.find("does not grant tools, permissions, or sandbox exceptions"),
              std::string::npos);
    EXPECT_NE(block.content.find("Plan the work and verify the result."), std::string::npos);
    EXPECT_NE(block.cache_key.find("delivery-team:1.2.0"), std::string::npos);
}

TEST(ExpertContextPrompt, MemberReceivesOnlyItsOwnInstructions) {
    auto expert = make_team();
    auto block = acecode::build_expert_context_prompt(&expert, "tester");
    EXPECT_NE(block.content.find("Test the assigned change thoroughly."), std::string::npos);
    EXPECT_EQ(block.content.find("Plan the work and verify the result."), std::string::npos);
    EXPECT_EQ(block.content.find("spawn_subagent(expert_member"), std::string::npos);
}

TEST(ExpertContextPrompt, TeamLeadOmitsUnavailableDelegationToolName) {
    auto expert = make_team();
    auto block = acecode::build_expert_context_prompt(
        &expert, std::string{}, false);
    EXPECT_NE(block.content.find("selected team members"), std::string::npos);
    EXPECT_NE(block.content.find("tester: Tester - QA"), std::string::npos);
    EXPECT_EQ(block.content.find("spawn_subagent"), std::string::npos);
}

// 触发场景:会话绑定了专家,同时设置里有全局自定义指令(开关开着)。
// 期望行为:全局自定义指令完全不进上下文,换成当前 Agent 自己的自定义指令;团队成员
//          用各自的;专家没填就一条自定义指令都没有(专家不吃全局配置)。
TEST(ExpertContextPrompt, ExpertCustomInstructionsReplaceGlobalOnes) {
    auto expert = make_team();
    expert.agents[0].custom_instructions = "Lead: answer with a verdict first.";
    expert.agents[1].custom_instructions = "Tester: list failing cases as a table.";
    acecode::CustomInstructionsConfig global;
    global.text = "GLOBAL: always reply in English.";

    auto lead = acecode::build_session_context_prompt(
        "/tmp", nullptr, nullptr, nullptr, 0, &global, {}, &expert);
    EXPECT_EQ(lead.content.find("GLOBAL: always reply in English."), std::string::npos);
    EXPECT_NE(lead.content.find("Lead: answer with a verdict first."), std::string::npos);
    EXPECT_EQ(lead.content.find("Tester: list failing cases"), std::string::npos);
    EXPECT_NE(lead.content.find("for the selected expert"), std::string::npos);

    auto member = acecode::build_session_context_prompt(
        "/tmp", nullptr, nullptr, nullptr, 0, &global, {}, &expert, "tester");
    EXPECT_NE(member.content.find("Tester: list failing cases as a table."), std::string::npos);
    EXPECT_EQ(member.content.find("Lead: answer with a verdict first."), std::string::npos);

    expert.agents[0].custom_instructions = " \n ";
    auto empty = acecode::build_session_context_prompt(
        "/tmp", nullptr, nullptr, nullptr, 0, &global, {}, &expert);
    EXPECT_EQ(empty.content.find("# Custom Instructions"), std::string::npos);
    EXPECT_EQ(empty.content.find("GLOBAL"), std::string::npos);

    // 没绑定专家时全局指令照常注入。
    auto plain = acecode::build_session_context_prompt(
        "/tmp", nullptr, nullptr, nullptr, 0, &global, {}, nullptr);
    EXPECT_NE(plain.content.find("GLOBAL: always reply in English."), std::string::npos);
}

// 触发场景:专家填了 / 没填自定义指令。
// 期望行为:专家组件块本身逐字节不变(自定义指令是单独的块),
//          没填的专家缓存键也不变,旧会话不会多出一次上下文更新。
TEST(ExpertContextPrompt, ExpertBlockIgnoresCustomInstructions) {
    auto expert = make_team();
    const auto before = acecode::build_expert_context_prompt(&expert);
    expert.agents[0].custom_instructions = "Lead: answer with a verdict first.";
    const auto after = acecode::build_expert_context_prompt(&expert);
    EXPECT_EQ(before.content, after.content);
    EXPECT_EQ(before.cache_key, after.cache_key);
    EXPECT_TRUE(acecode::build_expert_custom_instructions_context_prompt(nullptr).content.empty());
}

TEST(ExpertContextPrompt, ExpertPrecedesOtherDynamicSessionContext) {
    auto expert = make_team();
    auto block = acecode::build_session_context_prompt(
        "/tmp", nullptr, nullptr, nullptr, 0, nullptr, "git snapshot", &expert);
    const auto expert_pos = block.content.find("# Selected Expert Component");
    const auto git_pos = block.content.find("# Git Status");
    ASSERT_NE(expert_pos, std::string::npos);
    ASSERT_NE(git_pos, std::string::npos);
    EXPECT_LT(expert_pos, git_pos);
}

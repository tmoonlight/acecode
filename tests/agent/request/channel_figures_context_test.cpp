// 覆盖 agent/request/request_context 的「消息通道把图转成静态图片」说明:
//   - 最近一条真正的用户发言来自这样的通道(metadata.channel.figures == "image")才加这一节
//   - 之后从网页发言,这一节就收回(按最近一条判断)
//   - 后台任务通知这类内部 user 消息不算发言
//   - 说明文本固定,逐字节稳定(不打穿提示缓存)

#include <gtest/gtest.h>

#include "agent/request/request_context.hpp"
#include "llm/message_predicates.hpp"

namespace {

acecode::ChatMessage user(const std::string& text, nlohmann::json metadata = nlohmann::json::object()) {
    acecode::ChatMessage message;
    message.role = "user";
    message.content = text;
    message.metadata = std::move(metadata);
    return message;
}

// 场景:用户先在 IM(收静态图片)里发言,后来又在网页里发言。
// 期望:前一刻成立,后一刻不成立;没有任何用户发言时不成立。
TEST(ChannelFiguresContext, FollowsTheLatestUserMessage) {
    using acecode::agent::detail::latest_user_message_gets_still_figures;
    std::vector<acecode::ChatMessage> history;
    EXPECT_FALSE(latest_user_message_gets_still_figures(history));
    history.push_back(user("画张图", {{"channel", {{"platform", "example"}, {"figures", "image"}}}}));
    EXPECT_TRUE(latest_user_message_gets_still_figures(history));
    acecode::ChatMessage reply;
    reply.role = "assistant";
    reply.content = "好的";
    history.push_back(reply);
    EXPECT_TRUE(latest_user_message_gets_still_figures(history));
    history.push_back(user("网页里继续"));
    EXPECT_FALSE(latest_user_message_gets_still_figures(history));
    // 只收文字的通道(没有 figures 标记)也不成立。
    history.push_back(user("QQ 里", {{"channel", {{"platform", "qq"}}}}));
    EXPECT_FALSE(latest_user_message_gets_still_figures(history));
}

// 场景:IM 发言之后,会话收到一条后台任务通知(user 角色,但不是用户发言)。
// 期望:判断看的仍是那条 IM 发言,说明保持。
TEST(ChannelFiguresContext, InternalUserMessagesDoNotCount) {
    using acecode::agent::detail::latest_user_message_gets_still_figures;
    std::vector<acecode::ChatMessage> history{
        user("画张图", {{"channel", {{"figures", "image"}}}}),
        user("后台命令结束", {{acecode::kBackgroundTaskMetadataKey, {{"id", "t1"}}}})};
    EXPECT_TRUE(latest_user_message_gets_still_figures(history));
}

// 场景:同一个会话两次生成说明。期望:文本完全相同,并说清楚图在 IM 里是静态图片、交互不可用。
TEST(ChannelFiguresContext, TextIsStable) {
    const auto text = acecode::agent::detail::build_channel_figures_context_prompt();
    EXPECT_EQ(text, acecode::agent::detail::build_channel_figures_context_prompt());
    EXPECT_NE(text.find("still images"), std::string::npos);
    EXPECT_NE(text.find("where they appear in your reply"), std::string::npos);
    EXPECT_NE(text.find("```mermaid"), std::string::npos);
}

} // namespace

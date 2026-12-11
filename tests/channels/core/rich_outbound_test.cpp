#include <gtest/gtest.h>

#include "channels/core/projection.hpp"
#include "test_support/channels/core_fakes.hpp"

#include <filesystem>
#include <memory>
#include <thread>

// channels/core/projection 的富消息部分(docs/channel-platform-plugin.md「Rich messages」):
// 插件声明了流式与卡片能力时,助手回复边写边推草稿、写完发带 stream_id 的定稿;权限请求、提问、
// 「下一步」、出错说明做成卡片,状态变化发 update_card;卡片簿据此判断按钮是否已失效。
// 没有这些能力的平台(内置平台、老插件)一切照旧,另见 outbound_test.cpp。

namespace acecode::channels::core {
namespace {

using test::FakeSessions;
using test::FakeTransport;
using test::private_address;
using test::rich_capabilities;
using test::wait_until;

class RichOutbound : public ::testing::Test {
protected:
    void SetUp() override {
        home_dir = channels::test::temporary("rich-outbound");
        std::filesystem::create_directories(home_dir);
        home = std::make_unique<channels::test::Home>(home_dir);
        sessions.add_session("s-1", "C:/fake-no-workspace/s-1", "", true, "测试会话");
    }
    void TearDown() override {
        if (projection) projection->stop();
        projection.reset();
        home.reset();
        std::error_code ec;
        std::filesystem::remove_all(home_dir, ec);
    }
    void start(im::Capabilities caps = rich_capabilities()) {
        transport = std::make_shared<FakeTransport>("example", caps);
        slot->set(transport);
        BindingRecord record;
        record.address = private_address("me", "example", "me");
        record.session_id = "s-1";
        record.cwd = "C:/fake-no-workspace/s-1";
        record.no_workspace = true;
        projection = std::make_shared<Projection>(
            record, ProjectionDeps{&sessions, slot, [](const std::string&) { return std::vector<nlohmann::json>{}; }});
        projection->start();
    }
    void token(const std::string& text) { sessions.emit("s-1", SessionEventKind::Token, {{"text", text}}); }
    std::string joined_deltas() {
        std::string text;
        for (const auto& delta : transport->deltas()) text += delta.value("text", "");
        return text;
    }

    std::filesystem::path home_dir;
    std::unique_ptr<channels::test::Home> home;
    FakeSessions sessions;
    std::shared_ptr<FakeTransport> transport;
    std::shared_ptr<TransportSlot> slot = std::make_shared<TransportSlot>();
    std::shared_ptr<Projection> projection;
};

// 场景:插件声明了 text_stream,模型分三片写出回复,随后整条回复落盘。
// 期望:插件先收到草稿片段(seq 从 1 连续递增、offset 是之前的码点数,拼起来就是正文),
// 最后收到一条带同一个 stream_id 的定稿;定稿是唯一一条文字消息。
TEST_F(RichOutbound, StreamsDraftThenSendsFinalWithTheSameStreamId) {
    start();
    token("你好");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    token(",今天");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    token("天气不错。");
    sessions.assistant("s-1", "你好,今天天气不错。");
    ASSERT_TRUE(wait_until([&] { return transport->finals().size() == 1; }));
    const auto deltas = transport->deltas();
    ASSERT_FALSE(deltas.empty());
    std::size_t offset = 0;
    for (std::size_t i = 0; i < deltas.size(); ++i) {
        EXPECT_EQ(deltas[i].value("seq", 0u), i + 1);
        EXPECT_EQ(deltas[i].value("offset", 0u), offset);
        offset += utf8_codepoints(deltas[i].value("text", ""));
        EXPECT_EQ(deltas[i].value("stream_id", ""), deltas[0].value("stream_id", ""));
    }
    EXPECT_EQ(joined_deltas(), "你好,今天天气不错。");
    EXPECT_EQ(transport->finals()[0].value("stream_id", ""), deltas[0].value("stream_id", ""));
    EXPECT_EQ(transport->texts(), std::vector<std::string>{"你好,今天天气不错。"});
}

// 场景:插件处理不过来,排队中的草稿片段越积越多(模型一次吐出 300 片)。
// 期望:同一条流在出站队列里合并成少数几片,不会挤掉随后的权限请求卡片;
// 片段编号仍然连续(合并发生在编号之前)。
// 回归保护:逐字入队会让 256 条上限的队列丢掉更重要的消息。
TEST_F(RichOutbound, BurstOfTokensIsMergedAndDoesNotPushOutOtherMessages) {
    start();
    for (int i = 0; i < 300; ++i) token("字");
    sessions.emit("s-1", SessionEventKind::PermissionRequest, {{"request_id", "p1"}, {"tool", "bash"}});
    ASSERT_TRUE(wait_until([&] { return transport->card_of("permission").is_object(); }));
    const auto deltas = transport->deltas();
    EXPECT_LT(deltas.size(), 20u);
    for (std::size_t i = 0; i < deltas.size(); ++i) EXPECT_EQ(deltas[i].value("seq", 0u), i + 1);
    EXPECT_EQ(projection->stats().outbound_dropped, 0u);
}

// 场景:回复写到一半被判定输出损坏,整条丢弃重发(response_corrupted_retry);重发的回复正常写完。
// 期望:插件收到 stream_discard(reason=corrupted)撤掉草稿;重发用新的 stream_id,定稿只有一条。
TEST_F(RichOutbound, CorruptedReplyDiscardsTheDraft) {
    start();
    token("坏掉的开头");
    ASSERT_TRUE(wait_until([&] { return !transport->deltas().empty(); }));
    sessions.system("s-1", "模型输出损坏,正在重新生成", "response_corrupted_retry");
    token("重新写的");
    sessions.assistant("s-1", "重新写的");
    ASSERT_TRUE(wait_until([&] { return transport->finals().size() == 1; }));
    ASSERT_EQ(transport->discards().size(), 1u);
    EXPECT_EQ(transport->discards()[0].value("reason", ""), "corrupted");
    const auto first = transport->deltas().front().value("stream_id", "");
    EXPECT_EQ(transport->discards()[0].value("stream_id", ""), first);
    EXPECT_NE(transport->finals()[0].value("stream_id", ""), first);
}

// 场景:回复里有一段 visual 图表,逐片写出。
// 期望:草稿里从来不出现图表源码,定稿里图表换成占位行。
TEST_F(RichOutbound, VisualBlocksNeverReachTheDraft) {
    start();
    token("图:\n");
    token("```visual\n<svg>secret</svg>\n");
    token("```\n结尾");
    sessions.assistant("s-1", "图:\n```visual\n<svg>secret</svg>\n```\n结尾");
    ASSERT_TRUE(wait_until([&] { return transport->finals().size() == 1; }));
    EXPECT_EQ(joined_deltas().find("secret"), std::string::npos);
    EXPECT_EQ(transport->finals()[0].value("text", "").find("secret"), std::string::npos);
}

// 场景:没有声明任何富消息能力的平台(内置平台、老插件)收到同样的逐字事件。
// 期望:不推草稿、不发卡片,只在回复写完后发一条普通文字(与以前相同)。
TEST_F(RichOutbound, PlainPlatformsGetNoDraftsOrCards) {
    start(im::Capabilities{});
    token("你好");
    sessions.assistant("s-1", "你好");
    sessions.emit("s-1", SessionEventKind::PermissionRequest, {{"request_id", "p1"}, {"tool", "bash"}});
    ASSERT_TRUE(transport->wait_said("/approve p1"));
    EXPECT_TRUE(transport->deltas().empty());
    EXPECT_TRUE(transport->finals().empty());
    EXPECT_TRUE(transport->cards().empty());
    EXPECT_EQ(transport->texts()[0], "你好");
}

// 场景:插件能画卡片;会话发起权限请求,随后在 Desktop 里被允许。
// 期望:权限请求是 permission 卡片(按钮带 /approve p1),之后来一条 update_card(closed,已允许),
// 不再另发「权限请求 p1 已处理」文字;卡片处理前有效、处理后失效。
TEST_F(RichOutbound, PermissionCardIsClosedWhenAnswered) {
    start();
    sessions.emit("s-1", SessionEventKind::PermissionRequest, {{"request_id", "p1"}, {"tool", "bash"}, {"args", {{"command", "ls"}}}});
    ASSERT_TRUE(wait_until([&] { return transport->card_of("permission").is_object(); }));
    const auto card = transport->card_of("permission");
    EXPECT_EQ(card["actions"][0].value("command", ""), "/approve p1");
    EXPECT_EQ(projection->check_card(card.value("id", "")), Projection::CardCheck::Valid);
    sessions.emit("s-1", SessionEventKind::PermissionClosed, {{"request_id", "p1"}, {"choice", "allow"}});
    ASSERT_TRUE(wait_until([&] { return transport->updates().size() == 1; }));
    EXPECT_EQ(transport->updates()[0].value("card_id", ""), card.value("id", ""));
    EXPECT_EQ(transport->updates()[0].value("state", ""), "closed");
    EXPECT_EQ(transport->updates()[0].value("text", ""), "已允许");
    EXPECT_FALSE(transport->said("已处理"));
    EXPECT_EQ(projection->check_card(card.value("id", "")), Projection::CardCheck::Stale);
    EXPECT_EQ(projection->check_card("c_unknown"), Projection::CardCheck::Unknown);
}

// 场景:用户在 IM 里按下权限卡片的「允许」(/approve 先取走请求,随后会话发出 PermissionClosed)。
// 期望:卡片仍收到 closed 更新;不再补发「权限请求 p1 已处理」(IM 那边已经回复过「已允许」)。
// 回归保护:请求被 IM 取走后 PermissionClosed 曾直接跳过,卡片上的按钮一直亮着。
TEST_F(RichOutbound, ApprovingFromTheImStillClosesTheCard) {
    start();
    sessions.emit("s-1", SessionEventKind::PermissionRequest, {{"request_id", "p1"}, {"tool", "bash"}});
    ASSERT_TRUE(wait_until([&] { return transport->card_of("permission").is_object(); }));
    ASSERT_TRUE(projection->take_permission("p1"));
    sessions.emit("s-1", SessionEventKind::PermissionClosed, {{"request_id", "p1"}, {"choice", "allow"}});
    ASSERT_TRUE(wait_until([&] { return transport->updates().size() == 1; }));
    EXPECT_EQ(transport->updates()[0].value("state", ""), "closed");
    EXPECT_TRUE(transport->texts().empty());
}

// 场景:提问一批两题;回答第 1 题后出现第 2 题。
// 期望:每题一张 question 卡片;第 2 题出现时第 1 题卡片失效(/aq 不带编号,答的是正在问的那题,
// 点旧卡片会答错题),第 2 题卡片有效;整批关闭后第 2 题卡片收到 closed 更新。
TEST_F(RichOutbound, OnlyTheQuestionBeingAskedHasLiveButtons) {
    start();
    sessions.emit("s-1", SessionEventKind::QuestionRequest,
                  {{"request_id", "q1"},
                   {"questions",
                    {{{"id", "a"}, {"header", "一"}, {"text", "第一题?"}, {"options", {{{"label", "甲"}}, {{"label", "乙"}}}}},
                     {{"id", "b"}, {"header", "二"}, {"text", "第二题?"}, {"options", {{{"label", "丙"}}, {{"label", "丁"}}}}}}}});
    ASSERT_TRUE(wait_until([&] { return transport->cards().size() == 1; }));
    const auto first = transport->card_of("question");
    EXPECT_EQ(first.value("index", 0), 1);
    EXPECT_EQ(projection->check_card(first.value("id", "")), Projection::CardCheck::Valid);
    projection->emit_question_action(projection->with_questions(
        [](rc::ChannelQuestionBridge& questions) { return questions.handle_input("/aq 1"); }));
    ASSERT_TRUE(wait_until([&] { return transport->cards().size() >= 2; }));
    nlohmann::json second;
    for (const auto& card : transport->cards())
        if (card.value("type", "") == "question" && card.value("index", 0) == 2) second = card;
    ASSERT_TRUE(second.is_object());
    EXPECT_EQ(projection->check_card(first.value("id", "")), Projection::CardCheck::Stale);
    EXPECT_EQ(projection->check_card(second.value("id", "")), Projection::CardCheck::Valid);
    sessions.emit("s-1", SessionEventKind::QuestionClosed, {{"request_id", "q1"}, {"reason", "timeout"}});
    ASSERT_TRUE(wait_until([&] {
        for (const auto& update : transport->updates())
            if (update.value("card_id", "") == second.value("id", "") && update.value("text", "") == "已超时") return true;
        return false;
    }));
    EXPECT_EQ(projection->check_card(second.value("id", "")), Projection::CardCheck::Stale);
}

// 场景:回合以 task_complete 收尾,带「下一步」问题与按钮;之后用户发了新消息。
// 期望:插件收到 next_step 卡片(不是拼成一段的文字);用户一开口,这张卡片收到 expired 更新并失效。
TEST_F(RichOutbound, NextStepCardExpiresWhenTheUserMovesOn) {
    start();
    sessions.emit("s-1", SessionEventKind::ToolStart,
                  {{"tool", "task_complete"},
                   {"args", {{"summary", "改完了。"}, {"ask", "提交吗?"}, {"actions", {{{"label", "提交"}}}}}}});
    ASSERT_TRUE(wait_until([&] { return transport->card_of("next_step").is_object(); }));
    const auto card = transport->card_of("next_step");
    EXPECT_EQ(card.value("body", ""), "改完了。");
    EXPECT_TRUE(transport->texts().empty());
    sessions.emit("s-1", SessionEventKind::Message, {{"role", "user"}, {"content", "提交"}});
    ASSERT_TRUE(wait_until([&] { return transport->updates().size() == 1; }));
    EXPECT_EQ(transport->updates()[0].value("state", ""), "expired");
    EXPECT_EQ(projection->check_card(card.value("id", "")), Projection::CardCheck::Stale);
}

// 场景:一轮出错,插件能画提示卡片。
// 期望:出错原因是 level=error 的 notice 卡片,不冒充助手正文(send_text 没有收到它)。
TEST_F(RichOutbound, ErrorsBecomeErrorNotices) {
    start();
    sessions.emit("s-1", SessionEventKind::Error, {{"reason", "模型服务不可用"}});
    ASSERT_TRUE(wait_until([&] { return transport->card_of("notice").is_object(); }));
    const auto card = transport->card_of("notice");
    EXPECT_EQ(card.value("level", ""), "error");
    EXPECT_EQ(card.value("body", ""), "模型服务不可用");
    EXPECT_TRUE(transport->texts().empty());
}

// 场景:草稿写到一半,用户在 IM 里切到别的会话(旧投影转到后台)。
// 期望:插件收到 stream_discard,草稿不会一直挂在聊天里。
TEST_F(RichOutbound, MovingToBackgroundDiscardsTheDraft) {
    start();
    token("写了一半");
    ASSERT_TRUE(wait_until([&] { return !transport->deltas().empty(); }));
    projection->move_to_background("测试会话");
    ASSERT_TRUE(wait_until([&] { return transport->discards().size() == 1; }));
    EXPECT_EQ(transport->discards()[0].value("reason", ""), "ended");
}

} // namespace
} // namespace acecode::channels::core

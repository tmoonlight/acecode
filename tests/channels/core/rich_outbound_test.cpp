#include <gtest/gtest.h>

#include "channels/core/projection.hpp"
#include "image/channel_image.hpp"
#include "llm/inline_visual_blocks.hpp"
#include "session/attachment_store.hpp"
#include "session/session_storage.hpp"
#include "test_support/channels/core_fakes.hpp"
#include "utils/base64.hpp"

#include <algorithm>
#include <mutex>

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

// FakeTransport 分开记录文字和卡片。额外记下每张图之前的文字条数，投影停下后再读取。
struct RichTransport final : FakeTransport {
    using FakeTransport::FakeTransport;
    im::SendResult send_card(const im::Address& to, const nlohmann::json& card,
                             const nlohmann::json& context) override {
        if (card.value("type", "") == "image") {
            texts_before_image.push_back(texts().size());
            image_contexts.push_back(context);
        }
        return FakeTransport::send_card(to, card, context);
    }
    std::vector<std::size_t> texts_before_image;
    std::vector<nlohmann::json> image_contexts;
};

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
    void start(im::Capabilities caps = rich_capabilities(), ImageServices images = {}) {
        transport = std::make_shared<RichTransport>("example", caps);
        slot->set(transport);
        BindingRecord record;
        record.address = private_address("me", "example", "me");
        record.session_id = "s-1";
        record.cwd = "C:/fake-no-workspace/s-1";
        record.no_workspace = true;
        projection = std::make_shared<Projection>(
            record, ProjectionDeps{&sessions, slot, [](const std::string&) { return std::vector<nlohmann::json>{}; },
                                   std::move(images)});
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
    std::shared_ptr<RichTransport> transport;  // 测试与投影的 TransportSlot 共享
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

// 场景:插件声明了 session_id_tag,回复边写边推草稿,随后整条回复落盘。
// 期望:只有定稿这条 send_text 的末尾多一段 <session_id> 标签;草稿片段里不带。
TEST_F(RichOutbound, SessionIdTagIsAppendedToSentTextOnly) {
    auto caps = rich_capabilities();
    caps.session_id_tag = true;
    start(caps);
    token("好的");
    ASSERT_TRUE(wait_until([&] { return !transport->deltas().empty(); }));
    sessions.assistant("s-1", "好的");
    ASSERT_TRUE(wait_until([&] { return transport->finals().size() == 1; }));
    EXPECT_EQ(transport->texts(), std::vector<std::string>{"好的\n\n<session_id>s-1</session_id>"});
    EXPECT_EQ(joined_deltas(), "好的");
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

// 混合题组按题选择类型。切题时旧按钮失效,更新沿用各自的卡片类型和 ID。
TEST_F(RichOutbound, OnlyTheQuestionBeingAskedHasLiveButtons) {
    start();
    sessions.emit("s-1", SessionEventKind::QuestionRequest,
                  {{"request_id", "q1"},
                   {"questions",
                    {{{"id", "a"}, {"header", "一"}, {"text", "第一题?"}, {"options", {{{"label", "甲"}}, {{"label", "乙"}}}}},
                     {{"id", "b"}, {"header", "二"}, {"text", "第二题?"}, {"multiSelect", true},
                      {"options", {{{"label", "丙"}}, {{"label", "丁"}}}}}}}});
    ASSERT_TRUE(wait_until([&] { return transport->cards().size() == 1; }));
    const auto first = transport->card_of("question_single");
    ASSERT_TRUE(first.is_object());
    EXPECT_EQ(first["multi_select"], false);
    EXPECT_EQ(first.value("index", 0), 1);
    EXPECT_EQ(projection->check_card(first.value("id", "")), Projection::CardCheck::Valid);
    projection->emit_question_action(projection->with_questions(
        [](rc::ChannelQuestionBridge& questions) { return questions.handle_input("/aq 1"); }));
    // 先到的可能是「已记录第 1/2 题」的提示卡片:等第 2 题的卡片本身。
    ASSERT_TRUE(wait_until([&] { return transport->card_of("question_multi").is_object(); }));
    const auto second = transport->card_of("question_multi");
    EXPECT_EQ(second["index"], 2);
    EXPECT_EQ(second["multi_select"], true);
    EXPECT_TRUE(transport->card_of("question").is_null());
    ASSERT_EQ(transport->updates().size(), 1u);
    const auto expired = transport->updates().front();
    EXPECT_EQ(expired["card_id"], first["id"]);
    EXPECT_EQ(expired["type"], "question_single");
    EXPECT_EQ(expired["state"], "expired");
    EXPECT_EQ(projection->check_card(first.value("id", "")), Projection::CardCheck::Stale);
    EXPECT_EQ(projection->check_card(second.value("id", "")), Projection::CardCheck::Valid);
    sessions.emit("s-1", SessionEventKind::QuestionClosed, {{"request_id", "q1"}, {"reason", "timeout"}});
    ASSERT_TRUE(wait_until([&] { return transport->updates().size() == 2; }));
    const auto closed = transport->updates().back();
    EXPECT_EQ(closed["card_id"], second["id"]);
    EXPECT_EQ(closed["type"], "question_multi");
    EXPECT_EQ(closed["state"], "closed");
    EXPECT_EQ(closed["text"], "已超时");
    EXPECT_EQ(projection->check_card(second.value("id", "")), Projection::CardCheck::Stale);
}

TEST_F(RichOutbound, GenericQuestionIsUsedWhenOnlySingleHasASpecialRenderer) {
    im::Capabilities caps;
    caps.card_types = {"question", "question_single"};
    start(caps);
    sessions.emit("s-1", SessionEventKind::QuestionRequest,
                  {{"request_id", "q1"},
                   {"questions", {{{"id", "a"}, {"header", "一"}, {"text", "多选?"}, {"multiSelect", true},
                                   {"options", {{{"label", "甲"}}, {{"label", "乙"}}}}}}}});
    ASSERT_TRUE(wait_until([&] { return transport->card_of("question").is_object(); }));
    const auto card = transport->card_of("question");
    EXPECT_EQ(card["multi_select"], true);
    EXPECT_EQ(card["answer"]["separator"], ",");
    sessions.emit("s-1", SessionEventKind::QuestionClosed, {{"request_id", "q1"}, {"reason", "timeout"}});
    ASSERT_TRUE(wait_until([&] { return transport->updates().size() == 1; }));
    const auto update = transport->updates().front();
    EXPECT_EQ(update["card_id"], card["id"]);
    EXPECT_EQ(update["type"], "question");
    EXPECT_EQ(transport->cards().size(), 1u);
}

TEST_F(RichOutbound, MissingQuestionRendererFallsBackToTextOnce) {
    im::Capabilities caps;
    caps.card_types = {"question_single"};
    start(caps);
    sessions.emit("s-1", SessionEventKind::QuestionRequest,
                  {{"request_id", "q1"},
                   {"questions", {{{"id", "a"}, {"header", "一"}, {"text", "多选?"}, {"multiSelect", true},
                                   {"options", {{{"label", "甲"}}, {{"label", "乙"}}}}}}}});
    ASSERT_TRUE(transport->wait_said("多选?"));
    EXPECT_EQ(transport->texts().size(), 1u);
    sessions.emit("s-1", SessionEventKind::QuestionClosed, {{"request_id", "q1"}, {"reason", "timeout"}});
    projection->say("done", nlohmann::json::object());
    ASSERT_TRUE(transport->wait_said("done"));
    EXPECT_TRUE(transport->cards().empty());
    EXPECT_TRUE(transport->updates().empty());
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

TEST_F(RichOutbound, TranscriptErrorDiscardsDraftAndSendsOneErrorCard) {
    start();
    token("未完成");
    ASSERT_TRUE(wait_until([&] { return !transport->deltas().empty(); }));
    sessions.emit("s-1", SessionEventKind::Message,
                  {{"role", "error"}, {"content", "[Error] HTTP 401 Unauthorized"}});
    sessions.emit("s-1", SessionEventKind::Done, {{"outcome", "error"}});
    projection->stop();
    ASSERT_EQ(transport->cards().size(), 1u);
    const auto card = transport->card_of("notice");
    ASSERT_TRUE(card.is_object());
    EXPECT_EQ(card.value("level", ""), "error");
    EXPECT_EQ(card.value("body", ""), "[Error] HTTP 401 Unauthorized");
    EXPECT_EQ(transport->discards().size(), 1u);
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

// 一张小 PNG,代替浏览器截出来的图(由 4x4 的 PPM 转成)。
std::string tiny_png() {
    std::string ppm = "P6\n4 4\n255\n";
    // 两种颜色:整张同色会被当成没画出来的空白截图。
    for (int i = 0; i < 16; ++i) ppm += i % 2 ? std::string("\x20\x60\xC0", 3) : std::string("\xFF\xFF\xFF", 3);
    static const auto png = acecode::image::fit_image_for_channel(ppm, "image/x-portable-pixmap").bytes;
    return png;
}

// 记下每次请求渲染的类型与源码;fail 为真时报渲染失败。
struct RenderLog {
    std::mutex mu;
    std::vector<std::pair<std::string, std::string>> calls;
    bool fail = false;
};

ImageServices fake_images(const std::shared_ptr<RenderLog>& log) {
    ImageServices images;
    images.render_figure = [log](const std::string& kind, const std::string& source) {
        std::lock_guard<std::mutex> lock(log->mu);
        log->calls.emplace_back(kind, source);
        FigureRenderResult result;
        if (log->fail) {
            result.error = "no browser";
            return result;
        }
        result.ok = true;
        result.png = tiny_png();
        return result;
    };
    images.max_base64_bytes = [] { return std::size_t{300 * 1024}; };
    return images;
}

// 草稿只预览第一段。定稿按原序发送，所有段落和图都引用同一条用户消息。
TEST_F(RichOutbound, FiguresStayBetweenTheirTextSegments) {
    auto log = std::make_shared<RenderLog>();
    start(rich_capabilities(), fake_images(log));
    const nlohmann::json context{{"message_id", "m1"}};
    sessions.emit("s-1", SessionEventKind::Message,
                  {{"role", "user"}, {"metadata", {{"channel", {{"reply_context", context}}}}}});
    const std::string prefix = "前文\n```vi";
    const std::string rest = "sual\n<svg>s</svg>\n```\n\n中间\n```mermaid\ngraph TD; A-->B\n```\n后文";
    token(prefix);
    token(rest);
    sessions.assistant("s-1", prefix + rest);
    projection->stop();
    EXPECT_EQ(joined_deltas(), "前文\n");
    EXPECT_EQ(transport->texts(), (std::vector<std::string>{"前文", "中间", "后文"}));
    EXPECT_EQ(transport->texts_before_image, (std::vector<std::size_t>{1, 2}));
    for (const auto& sent : transport->sent()) EXPECT_EQ(sent.context, context);
    EXPECT_EQ(transport->image_contexts, (std::vector<nlohmann::json>{context, context}));
    ASSERT_EQ(transport->finals().size(), 1u);
    EXPECT_EQ(transport->finals()[0].value("text", ""), "前文");
    ASSERT_FALSE(transport->deltas().empty());
    EXPECT_EQ(transport->finals()[0].value("stream_id", ""), transport->deltas()[0].value("stream_id", ""));
    EXPECT_TRUE(transport->discards().empty());
    const auto cards = transport->cards();
    ASSERT_EQ(cards.size(), 2u);
    EXPECT_EQ(cards[0].value("type", ""), "image");
    EXPECT_EQ(cards[0].value("kind", ""), "visual");
    EXPECT_EQ(cards[0].value("index", 0), 1);
    EXPECT_EQ(cards[0].value("mime_type", ""), "image/png");
    EXPECT_EQ(cards[0].value("data", ""), base64_encode(tiny_png()));
    EXPECT_EQ(cards[1].value("kind", ""), "mermaid");
    EXPECT_EQ(cards[1].value("index", 0), 2);
    EXPECT_EQ(cards[1].value("stream_id", ""), transport->finals()[0].value("stream_id", ""));
    std::lock_guard<std::mutex> lock(log->mu);
    ASSERT_EQ(log->calls.size(), 2u);
    EXPECT_EQ(log->calls[0], (std::pair<std::string, std::string>{"visual", "<svg>s</svg>"}));
    EXPECT_EQ(log->calls[1], (std::pair<std::string, std::string>{"mermaid", "graph TD; A-->B"}));
}

// 关闭流式并开启回合合并时，前一条消息不能留到图片之后。保留缩进和作者自己写的图号。
TEST_F(RichOutbound, FiguresFlushBatchedTextAndSkipBlankSegments) {
    auto caps = rich_capabilities();
    caps.text_stream = false;
    caps.batch_turn_output = true;
    start(caps, fake_images(std::make_shared<RenderLog>()));
    sessions.assistant("s-1", "上一条");
    sessions.assistant("s-1", "\r\n~~~visual\r\n<svg/>\r\n~~~\r\n \t\r\n```mermaid\nA-->B\n```\n\n    [图 1]\n下文");
    projection->stop();
    EXPECT_EQ(transport->texts(), (std::vector<std::string>{"上一条", "    [图 1]\n下文"}));
    EXPECT_EQ(transport->texts_before_image, (std::vector<std::size_t>{1, 1}));
    EXPECT_TRUE(transport->finals().empty());
    for (const auto& card : transport->cards()) EXPECT_FALSE(card.contains("stream_id"));
}

TEST_F(RichOutbound, FigureFirstReplyDiscardsAnEarlierDraftBeforeSendingTheCaption) {
    start(rich_capabilities(), fake_images(std::make_shared<RenderLog>()));
    token("先前的草稿");
    sessions.assistant("s-1", "```visual\n<svg/>\n```\n说明");
    projection->stop();
    EXPECT_EQ(transport->texts_before_image, (std::vector<std::size_t>{0}));
    EXPECT_EQ(transport->texts(), std::vector<std::string>{"说明"});
    EXPECT_TRUE(transport->finals().empty());
    ASSERT_EQ(transport->discards().size(), 1u);
    EXPECT_EQ(transport->discards()[0].value("reason", ""), "replaced");
}

// 画不出图时，visual 占位行与 mermaid 源码各自在原位发出，后文仍能到达。
TEST_F(RichOutbound, FiguresFallBackToTextWhenTheyCannotBeRendered) {
    auto log = std::make_shared<RenderLog>();
    log->fail = true;
    start(rich_capabilities(), fake_images(log));
    const std::string mermaid = "```mermaid\ngraph TD; A-->B\n```";
    sessions.assistant("s-1", "看图\n```visual\n<svg/>\n```\n说明\n" + mermaid + "\n结尾");
    projection->stop();
    EXPECT_EQ(transport->texts(), (std::vector<std::string>{"看图", kInlineVisualPlaceholder, "说明", mermaid, "结尾"}));
    EXPECT_TRUE(transport->cards().empty());
}

// 场景:整条回复只有一张图(边写边推过草稿)。
// 期望:不发一条只有「[图 1]」的文字;草稿撤掉,只发那张图片。
TEST_F(RichOutbound, FigureOnlyRepliesSendJustTheImage) {
    auto log = std::make_shared<RenderLog>();
    start(rich_capabilities(), fake_images(log));
    token("好的,");
    ASSERT_TRUE(wait_until([&] { return !transport->deltas().empty(); }));
    sessions.assistant("s-1", "```visual\n<svg/>\n```");
    ASSERT_TRUE(wait_until([&] { return transport->cards().size() == 1; }));
    EXPECT_TRUE(transport->texts().empty());
    ASSERT_EQ(transport->discards().size(), 1u);
}

// 场景:插件能收图片;AI 调浏览器截图看了一张图,随后又用 image_generate 生成了一张图
// (两个工具结果都带图片附件,即网页上的「已查看 N 张图像」)。
// 期望:每张图在回复文字之前单独发一条 image 卡片:截图是 kind viewed、标题「已查看图像」,
// 生成的是 kind generated、标题「已生成图像」;都带原生工具名与 tool_call_id,data 解码后就是那张 PNG。
// 回归:以前这些图发成 kind attachment、没有标题,IM 里看不出这是 AI 看过的图。
TEST_F(RichOutbound, ToolResultImagesSayTheAiLookedAtThem) {
    start();
    const auto project = SessionStorage::get_project_dir("C:/fake-no-workspace/s-1");
    std::string error;
    const auto shot = save_attachment(project, "s-1", "page.png", "image/png", tiny_png(), &error);
    ASSERT_TRUE(shot.has_value()) << error;
    const auto made = save_attachment(project, "s-1", "made.png", "image/png", tiny_png(), &error);
    ASSERT_TRUE(made.has_value()) << error;
    sessions.emit("s-1", SessionEventKind::ToolEnd,
                  {{"tool", "browser_screenshot"}, {"tool_call_id", "call-1"},
                   {"attachments", {{{"id", shot->id}}}}});
    sessions.emit("s-1", SessionEventKind::ToolEnd,
                  {{"tool", "image_generate"}, {"tool_call_id", "call-2"},
                   {"attachments", {{{"id", made->id}}}}});
    ASSERT_TRUE(wait_until([&] { return transport->cards().size() == 2; }));
    const auto cards = transport->cards();
    EXPECT_EQ(cards[0].value("type", ""), "image");
    EXPECT_EQ(cards[0].value("kind", ""), "viewed");
    EXPECT_EQ(cards[0].value("title", ""), "已查看图像");
    EXPECT_EQ(cards[0].value("tool", ""), "browser_screenshot");
    EXPECT_EQ(cards[0].value("tool_call_id", ""), "call-1");
    EXPECT_EQ(cards[0].value("name", ""), "page.png");
    EXPECT_EQ(base64_decode(cards[0].value("data", "")).value_or(""), tiny_png());
    EXPECT_EQ(cards[1].value("kind", ""), "generated");
    EXPECT_EQ(cards[1].value("title", ""), "已生成图像");
    EXPECT_EQ(cards[1].value("tool", ""), "image_generate");
    EXPECT_TRUE(transport->sent().empty());
}

// 场景:插件没有声明 image(只有别的卡片)。期望:图照旧换成占位行留在正文里,不请求渲染。
TEST_F(RichOutbound, PluginsWithoutImageCardsKeepThePlaceholder) {
    auto log = std::make_shared<RenderLog>();
    auto caps = rich_capabilities();
    caps.card_types.erase(std::remove(caps.card_types.begin(), caps.card_types.end(), "image"), caps.card_types.end());
    start(caps, fake_images(log));
    const std::string mermaid = "```mermaid\ngraph TD; A-->B\n```";
    sessions.assistant("s-1", "看图\n```visual\n<svg/>\n```\n" + mermaid);
    projection->stop();
    EXPECT_EQ(transport->texts(), std::vector<std::string>{"看图\n" + std::string(kInlineVisualPlaceholder) + "\n" + mermaid});
    std::lock_guard<std::mutex> lock(log->mu);
    EXPECT_TRUE(log->calls.empty());
}

} // namespace
} // namespace acecode::channels::core


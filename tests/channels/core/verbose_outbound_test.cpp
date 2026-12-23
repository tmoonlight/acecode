#include <gtest/gtest.h>

#include "channels/core/projection.hpp"
#include "llm/inline_visual_blocks.hpp"
#include "session/attachment_store.hpp"
#include "session/session_storage.hpp"
#include "test_support/channels/core_fakes.hpp"

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// channels/core/projection 的回复发送方式(config.json channels.verbose,IM 里的 /verbose):
// 关 = 每轮只发最后一条回复,开 = 每一步都发。事件顺序照真实回合:一步以 ModelStepStart 开头,
// 正文在工具调用之前发出,ModelStepFinish 在这一步的工具都跑完之后;没有工具调用的一步就是答复。

namespace acecode::channels::core {
namespace {

using test::FakeSessions;
using test::FakeTransport;
using test::private_address;
using test::rich_capabilities;
using test::wait_until;
using Texts = std::vector<std::string>;

class VerboseOutbound : public ::testing::Test {
protected:
    void SetUp() override {
        home_dir = channels::test::temporary("verbose-outbound");
        std::filesystem::create_directories(home_dir);
        home = std::make_unique<channels::test::Home>(home_dir);
        sessions.add_session("s-1", cwd, "", true, "测试会话");
    }
    void TearDown() override {
        if (projection) projection->stop();
        projection.reset();
        home.reset();
        std::error_code ec;
        std::filesystem::remove_all(home_dir, ec);
    }
    void start(im::Capabilities caps = {}) {
        transport = std::make_shared<FakeTransport>("example", caps);
        slot->set(transport);
        BindingRecord record;
        record.address = private_address("me", "example", "me");
        record.session_id = "s-1";
        record.cwd = cwd;
        record.no_workspace = true;
        projection = std::make_shared<Projection>(
            record, ProjectionDeps{&sessions, slot, [](const std::string&) { return std::vector<nlohmann::json>{}; },
                                   {}, [this] { return verbose.load(); }});
        projection->start();
        user();
    }

    void user() {
        sessions.emit("s-1", SessionEventKind::Message, {{"role", "user"}, {"content", "问题"}});
    }
    void step_start() { sessions.emit("s-1", SessionEventKind::ModelStepStart, {{"step_index", ++step}}); }
    void step_finish(const std::string& reason = "stop") {
        sessions.emit("s-1", SessionEventKind::ModelStepFinish, {{"step_index", step}, {"reason", reason}});
    }
    void token(const std::string& text) { sessions.emit("s-1", SessionEventKind::Token, {{"text", text}}); }
    void tool_start(const std::string& tool, const nlohmann::json& args = nlohmann::json::object()) {
        sessions.emit("s-1", SessionEventKind::ToolStart, {{"tool", tool}, {"args", args}});
    }
    void tool_end(const std::string& tool, const nlohmann::json& attachments = nlohmann::json::array()) {
        sessions.emit("s-1", SessionEventKind::ToolEnd, {{"tool", tool}, {"attachments", attachments}});
    }
    // 一步过程:正文(可空)+ 一次工具调用。
    void tool_step(const std::string& text, const std::string& tool = "bash") {
        step_start();
        if (!text.empty()) sessions.assistant("s-1", text);
        tool_start(tool);
        tool_end(tool);
        step_finish("tool_calls");
    }
    void answer(const std::string& text) {
        step_start();
        sessions.assistant("s-1", text);
        step_finish();
    }
    void turn_end(const std::string& outcome = "completed") {
        sessions.emit("s-1", SessionEventKind::BusyChanged, {{"busy", false}, {"outcome", outcome}});
        sessions.emit("s-1", SessionEventKind::Done, {{"outcome", outcome}});
    }
    // 停掉投影会排空出站队列,之后读到的就是全部输出。
    Texts all_texts() {
        projection->stop();
        return transport->texts();
    }

    const std::string cwd = "C:/fake-no-workspace/s-1";
    std::filesystem::path home_dir;
    std::unique_ptr<channels::test::Home> home;
    FakeSessions sessions;
    std::atomic<bool> verbose{false};
    int step = 0;
    std::shared_ptr<FakeTransport> transport;
    std::shared_ptr<TransportSlot> slot = std::make_shared<TransportSlot>();
    std::shared_ptr<Projection> projection;
};

// 场景:默认设置,一轮里两步过程(都带说明文字)加一步答复。
// 期望:只收到答复,而且答复那一步写完就发,不用等回合结束事件。
TEST_F(VerboseOutbound, OffSendsOnlyTheAnswerAsSoonAsItIsWritten) {
    start();
    tool_step("我先看看目录。");
    tool_step("再跑一遍测试。");
    answer("修好了,测试全过。");
    ASSERT_TRUE(transport->wait_said("修好了,测试全过。"));  // 还没有 Done
    turn_end();
    EXPECT_EQ(all_texts(), Texts{"修好了,测试全过。"});
}

TEST_F(VerboseOutbound, TranscriptErrorFollowsHeldTextAndKeepsTheOriginalReplyContext) {
    im::Capabilities caps;
    caps.batch_turn_output = true;
    start(caps);
    sessions.emit("s-1", SessionEventKind::Message,
                  {{"role", "user"}, {"metadata", {{"channel", {{"reply_context", {{"msg_id", "m1"}}}}}}}});
    tool_step("已读取文件");
    step_start();
    sessions.emit("s-1", SessionEventKind::Message,
                  {{"role", "error"}, {"content", "[Error] HTTP 451 quota exhausted"}});
    step_finish("error");
    turn_end("error");
    EXPECT_EQ(all_texts(), Texts{"已读取文件\n\n[Error] HTTP 451 quota exhausted"});
    const auto sent = transport->sent();
    ASSERT_EQ(sent.size(), 1u);
    EXPECT_EQ(sent.front().context.value("msg_id", ""), "m1");
}

// 场景:同样的一轮,设置为每一步都发。
// 期望:三条都按顺序收到。
TEST_F(VerboseOutbound, OnSendsEveryStep) {
    verbose = true;
    start();
    tool_step("我先看看目录。");
    tool_step("再跑一遍测试。");
    answer("修好了,测试全过。");
    turn_end();
    EXPECT_EQ(all_texts(), (Texts{"我先看看目录。", "再跑一遍测试。", "修好了,测试全过。"}));
}

// 场景:回合进行到第二步时机主发 /verbose on。
// 期望:正留着的那条补发,之后每一步都发;已经被取代的第一条不补。
TEST_F(VerboseOutbound, TurningOnMidTurnReleasesTheHeldStep) {
    start();
    tool_step("第一步");
    tool_step("第二步");
    verbose = true;
    tool_step("第三步");
    answer("答复");
    turn_end();
    EXPECT_EQ(all_texts(), (Texts{"第二步", "第三步", "答复"}));
}

// 场景:回合进行到一半时机主发 /verbose off。
// 期望:从下一步起不再发过程,最后只补一条答复。
TEST_F(VerboseOutbound, TurningOffMidTurnStopsInterimSteps) {
    verbose = true;
    start();
    tool_step("第一步");
    verbose = false;
    tool_step("第二步");
    answer("答复");
    turn_end();
    EXPECT_EQ(all_texts(), (Texts{"第一步", "答复"}));
}

// 场景:模型边说明边调用需要确认的工具;更早一步也有说明。
// 期望:权限请求之前先发这一步的说明(对方才知道为什么要确认),更早的不发。
TEST_F(VerboseOutbound, PermissionRequestBringsItsOwnStepText) {
    start();
    tool_step("先看看有哪些旧文件。");
    step_start();
    sessions.assistant("s-1", "这三个目录没用了,准备删掉。");
    tool_start("bash");
    sessions.emit("s-1", SessionEventKind::PermissionRequest, {{"request_id", "p1"}, {"tool", "bash"}});
    tool_end("bash");
    step_finish("tool_calls");
    answer("删完了。");
    turn_end();
    const auto texts = all_texts();
    ASSERT_EQ(texts.size(), 3u);
    EXPECT_EQ(texts[0], "这三个目录没用了,准备删掉。");
    EXPECT_NE(texts[1].find("/approve p1"), std::string::npos);
    EXPECT_EQ(texts[2], "删完了。");
}

// 场景:模型写完方案对比后提问;另一次提问那一步没有文字,只有更早一步的说明。
// 期望:前者先发方案再发问题;后者只发问题,不翻出旧说明。
TEST_F(VerboseOutbound, QuestionBringsItsOwnStepTextOnly) {
    const auto ask = [this](const std::string& id) {
        tool_start("AskUserQuestion");
        sessions.emit("s-1", SessionEventKind::QuestionRequest,
                      {{"request_id", id},
                       {"questions", {{{"id", "pick"}, {"header", "方案"}, {"text", "选哪个?"},
                                       {"options", {{{"label", "A"}}, {{"label", "B"}}}}}}}});
        sessions.emit("s-1", SessionEventKind::QuestionClosed, {{"request_id", id}, {"reason", "answered"}});
        tool_end("AskUserQuestion");
        step_finish("tool_calls");
    };
    start();
    step_start();
    sessions.assistant("s-1", "A 快但占内存,B 慢但省。");
    ask("q1");
    tool_step("按 A 做,先改配置。");
    step_start();
    ask("q2");
    answer("完成。");
    turn_end();
    const auto texts = all_texts();
    ASSERT_GE(texts.size(), 4u);
    EXPECT_EQ(texts[0], "A 快但占内存,B 慢但省。");
    EXPECT_NE(texts[1].find("选哪个?"), std::string::npos);
    for (const auto& text : texts) EXPECT_EQ(text.find("先改配置"), std::string::npos) << text;
    EXPECT_EQ(texts.back(), "完成。");
}

// 场景:最后一步写出完整答复并调用 task_complete;之前有一步过程。
// 期望:答复在前、总结在后,过程不发。
TEST_F(VerboseOutbound, TaskCompleteKeepsTheAnswerBeforeTheSummary) {
    start();
    tool_step("先看代码。");
    step_start();
    sessions.assistant("s-1", "完整答复:改了两处。");
    tool_start("task_complete", {{"summary", "已修复登录"}});
    tool_end("task_complete");
    step_finish("tool_calls");
    turn_end();
    const auto texts = all_texts();
    ASSERT_EQ(texts.size(), 2u);
    EXPECT_EQ(texts[0], "完整答复:改了两处。");
    EXPECT_NE(texts[1].find("已修复登录"), std::string::npos);
}

// 场景:最后一步只调用 task_complete,没有正文;之前有一步过程。
// 期望:只收到总结。
TEST_F(VerboseOutbound, TaskCompleteAloneReplacesEarlierSteps) {
    start();
    tool_step("先看代码。");
    step_start();
    tool_start("task_complete", {{"summary", "已修复登录"}});
    tool_end("task_complete");
    step_finish("tool_calls");
    turn_end();
    const auto texts = all_texts();
    ASSERT_EQ(texts.size(), 1u);
    EXPECT_NE(texts[0].find("已修复登录"), std::string::npos);
}

// 场景:两步过程之后用户停止回合,没有等到答复。
// 期望:回合结束时发最后一条说明,对方不会什么都收不到;只发一次(BusyChanged 与 Done 都会来)。
TEST_F(VerboseOutbound, AbortedTurnSendsTheLastStep) {
    start();
    tool_step("第一步");
    tool_step("第二步");
    turn_end("aborted");
    EXPECT_EQ(all_texts(), Texts{"第二步"});
}

// 场景:答复写完时用户的插话正好加入同一回合,模型接着做完插话再答一次。
// 期望:两条答复都收到,第一条不会被当成过程丢掉。
TEST_F(VerboseOutbound, SteeredTurnKeepsBothAnswers) {
    start();
    answer("第一个问题的答复");
    user();
    tool_step("看看第二个问题。");
    answer("第二个问题的答复");
    turn_end();
    EXPECT_EQ(all_texts(), (Texts{"第一个问题的答复", "第二个问题的答复"}));
}

// 场景:模型把工具调用写成了正文,被要求重来(ModelStepFinish 的 reason 以 retry 结尾),随后给出答复。
// 期望:作废的那一步不发。
TEST_F(VerboseOutbound, RetriedStepIsNotAnAnswer) {
    start();
    step_start();
    sessions.assistant("s-1", "作废的一步");
    step_finish("text_tool_call_retry");
    answer("答复");
    turn_end();
    EXPECT_EQ(all_texts(), Texts{"答复"});
}

// 场景:过程里的工具产出一张图,图之后才有答复。
// 期望:图照常立即发出,但不把过程说明一起带出来。
TEST_F(VerboseOutbound, ToolFilesAreStillSentWithoutInterimText) {
    start();
    std::string error;
    const auto stored =
        save_attachment(SessionStorage::get_project_dir(cwd), "s-1", "out.png", "image/png", "png-bytes", &error);
    ASSERT_TRUE(stored.has_value()) << error;
    step_start();
    sessions.assistant("s-1", "正在画图。");
    tool_start("image_generate");
    tool_end("image_generate", {{{"id", stored->id}}});
    step_finish("tool_calls");
    ASSERT_TRUE(wait_until([&] { return transport->sent_count() == 1; }));
    EXPECT_EQ(transport->sent()[0].file, "out.png");
    answer("画好了。");
    turn_end();
    projection->stop();
    const auto sent = transport->sent();
    ASSERT_EQ(sent.size(), 2u);
    EXPECT_EQ(sent[1].text, "画好了。");
}

// 场景:QQ 这类按回合合并输出的平台。
// 期望:关着时合并结果里只有答复,不含过程。
TEST_F(VerboseOutbound, BatchingPlatformsGetOnlyTheAnswer) {
    im::Capabilities caps;
    caps.batch_turn_output = true;
    start(caps);
    tool_step("过程");
    answer("答复");
    turn_end();
    EXPECT_EQ(all_texts(), Texts{"答复"});
}

// 场景:会话执行到一半,IM 会话切到了别的会话(这个转入后台)。
// 期望:过程不会在切走的那一刻冒出来;结束时只有「后台会话已完成」提示。
TEST_F(VerboseOutbound, MovingToBackgroundDropsInterimText) {
    start();
    tool_step("过程");
    projection->move_to_background("旧会话");
    answer("答复");
    turn_end();
    const auto texts = all_texts();
    ASSERT_EQ(texts.size(), 1u);
    EXPECT_NE(texts[0].find("后台会话「旧会话」已完成"), std::string::npos);
}

// 场景:插件平台声明了流式,过程说明很短,答复很长。
// 期望:短说明不出草稿(不会先冒出来再撤回);答复写够 200 字开始推草稿,offset 从 0 起连续,
// 定稿带同一个 stream_id,没有任何撤回。
TEST_F(VerboseOutbound, ShortStepsNeverAppearAsDrafts) {
    start(rich_capabilities());
    step_start();
    token("我先看看。");
    sessions.assistant("s-1", "我先看看。");
    tool_start("bash");
    tool_end("bash");
    step_finish("tool_calls");
    step_start();
    std::string text;
    for (int i = 0; i < 300; ++i) {
        token("字");
        text += "字";
    }
    sessions.assistant("s-1", text);
    step_finish();
    turn_end();
    EXPECT_EQ(all_texts(), Texts{text});
    const auto deltas = transport->deltas();
    ASSERT_FALSE(deltas.empty());
    EXPECT_EQ(deltas[0].value("offset", 99u), 0u);
    EXPECT_GE(utf8_codepoints(deltas[0].value("text", "")), 200u);
    ASSERT_EQ(transport->finals().size(), 1u);
    EXPECT_EQ(transport->finals()[0].value("stream_id", ""), deltas[0].value("stream_id", ""));
    EXPECT_TRUE(transport->discards().empty());
}

// 场景:流式平台上过程说明很长,草稿已经推出去,随后发现这一步调用了工具。
// 期望:下一步开始时撤回草稿(reason replaced),过程没有定稿;短答复当普通消息发,不带 stream_id。
TEST_F(VerboseOutbound, LongInterimDraftIsWithdrawn) {
    start(rich_capabilities());
    std::string interim;
    step_start();
    for (int i = 0; i < 250; ++i) {
        token("长");
        interim += "长";
    }
    sessions.assistant("s-1", interim);
    tool_start("bash");
    tool_end("bash");
    step_finish("tool_calls");
    step_start();
    token("好了。");
    sessions.assistant("s-1", "好了。");
    step_finish();
    turn_end();
    EXPECT_EQ(all_texts(), Texts{"好了。"});
    ASSERT_FALSE(transport->deltas().empty());
    ASSERT_EQ(transport->discards().size(), 1u);
    EXPECT_EQ(transport->discards()[0].value("reason", ""), "replaced");
    EXPECT_TRUE(transport->finals().empty());
}

// 场景:流式平台,长过程的草稿已经推出去,这一步还没结束时机主发 /verbose on,随后照常继续。
// 期望:那条草稿直接定稿(同一个 stream_id),不撤回再重发;之后的答复正常收到。
TEST_F(VerboseOutbound, TurningOnKeepsTheVisibleDraft) {
    start(rich_capabilities());
    std::string interim;
    step_start();
    for (int i = 0; i < 250; ++i) {
        token("长");
        interim += "长";
    }
    sessions.assistant("s-1", interim);
    tool_start("bash");
    verbose = true;
    tool_end("bash");
    step_finish("tool_calls");
    answer("好了。");
    turn_end();
    EXPECT_EQ(all_texts(), (Texts{interim, "好了。"}));
    EXPECT_TRUE(transport->discards().empty());
    ASSERT_FALSE(transport->finals().empty());
    EXPECT_EQ(transport->finals()[0].value("stream_id", ""), transport->deltas()[0].value("stream_id", ""));
}

// 场景:流式平台,过程之后模型开始写长答复,写到一半出错,整条没有落盘。
// 期望:写了一半的草稿撤回,不会被更早一步的说明当成定稿替换;最后一条说明单独发。
TEST_F(VerboseOutbound, HalfWrittenDraftIsNotReplacedByAnEarlierStep) {
    start(rich_capabilities());
    tool_step("第一步");
    step_start();
    for (int i = 0; i < 250; ++i) token("半");
    step_finish("error");
    turn_end("error");
    EXPECT_EQ(all_texts(), Texts{"第一步"});
    EXPECT_TRUE(transport->finals().empty());
    EXPECT_EQ(transport->discards().size(), 1u);
}

// 场景:过程与答复里都有 visual 图,平台画不了图。
// 期望:过程里的不发,答复照旧换成占位文字。
TEST_F(VerboseOutbound, FiguresInInterimStepsAreNotSent) {
    start();
    tool_step("草图:\n```visual\n<svg id=\"a\"/>\n```");
    answer("结果:\n```visual\n<svg id=\"b\"/>\n```");
    turn_end();
    const auto texts = all_texts();
    ASSERT_EQ(texts.size(), 1u);
    EXPECT_NE(texts[0].find("结果:"), std::string::npos);
    EXPECT_NE(texts[0].find(kInlineVisualPlaceholder), std::string::npos);
}

} // namespace
} // namespace acecode::channels::core

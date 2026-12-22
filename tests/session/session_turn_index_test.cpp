// 覆盖 session/session_turn_index.hpp:从会话记录列出用户的全部提问。
// 背景:对话左侧的回合圆点以前只数已加载的一页记录,长会话的数量对不上
// (86 轮只有 34 个圆点);现在没加载的部分由这份目录补上。这里锁住三件事:
// 「什么算一次提问」与网页一致、位置与历史接口一致、增量读取不漏不重。

#include "session/inter_agent_message.hpp"
#include "session/session_history_page.hpp"
#include "session/session_load_metrics.hpp"
#include "session/session_serializer.hpp"
#include "session/session_turn_index.hpp"
#include "utils/encoding.hpp"
#include "utils/uuid.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

namespace {

using acecode::ChatMessage;

struct TurnFixture {
    std::filesystem::path directory =
        std::filesystem::temp_directory_path() / ("ace-turns-" + acecode::generate_uuid());
    std::filesystem::path path = directory / "session.jsonl";
    TurnFixture() { std::filesystem::create_directories(directory); }
    ~TurnFixture() {
        std::error_code ec;
        std::filesystem::remove_all(directory, ec);
    }
    void append(const ChatMessage& message) const {
        std::ofstream(path, std::ios::binary | std::ios::app) << acecode::serialize_message(message) << "\n";
    }
    void replace(const std::vector<ChatMessage>& messages) const {
        acecode::SessionStorage::write_messages(path.string(), messages);
    }
};

ChatMessage message(std::string role, std::string content, std::string uuid = {}) {
    ChatMessage result;
    result.role = std::move(role);
    result.content = std::move(content);
    result.uuid = std::move(uuid);
    return result;
}

} // namespace

// 场景:记录里混着后台任务通知、agent 间信封、目标续跑的隐藏上下文、元数据和工具结果,
//       它们有的也是 user 角色。
// 期望:只有用户说的话算提问,只带附件的也算;正文里引用的 "role":"user" 不算。
// 回归:多算一条,圆点就比界面上的用户消息多一个。
TEST(SessionTurnIndex, CountsOnlyWhatTheUserAsked) {
    TurnFixture fixture;
    fixture.append(message("user", "第一问", "u-1"));
    fixture.append(message("assistant", "第一答"));

    auto background = message("user", "<background-task>done</background-task>");
    background.metadata = {{"background_task", {{"id", "t1"}, {"kind", "shell"}, {"event", "finished"}}}};
    fixture.append(background);

    acecode::mesh::InterAgentEnvelope envelope;
    envelope.recipient = "/root";
    envelope.sender = "/root/a";
    envelope.payload = "hi";
    auto inter_agent = message("user", acecode::mesh::render_inter_agent_message(envelope));
    inter_agent.metadata = {
        {acecode::mesh::kInterAgentMetadataKey, acecode::mesh::inter_agent_metadata(envelope)}};
    ASSERT_TRUE(acecode::mesh::is_inter_agent_message(inter_agent));
    fixture.append(inter_agent);

    auto goal = message("user", "continue");
    goal.metadata = {{"hidden_goal_context", true}};
    fixture.append(goal);
    auto meta = message("user", "context");
    meta.is_meta = true;
    fixture.append(meta);
    fixture.append(message("tool", R"({"role":"user","content":"引用的内容"})"));

    auto attachment = message("user", "", "u-2");
    attachment.content_parts = nlohmann::json::array({{{"type", "image"}, {"name", "a.png"}}});
    fixture.append(attachment);

    acecode::SessionTurnIndex index;
    const auto result = index.query(fixture.path.string(), 100);
    ASSERT_EQ(result.turns.size(), 2u);
    EXPECT_EQ(result.total, 2u);
    EXPECT_EQ(result.turns[0].id, "u-1");
    EXPECT_EQ(result.turns[0].question, "第一问");
    EXPECT_EQ(result.turns[0].answer, "第一答");
    EXPECT_EQ(result.turns[1].id, "u-2");
    EXPECT_TRUE(result.turns[1].question.empty());
}

// 场景:点一个没加载的圆点,网页拿目录里的位置去请求 from_position。
// 期望:位置就是历史接口的 message_position,读回来的第一条正是那次提问。
TEST(SessionTurnIndex, PositionsMatchTheHistoryPages) {
    TurnFixture fixture;
    for (int turn = 0; turn < 30; ++turn) {
        fixture.append(message("user", "question-" + std::to_string(turn), "u-" + std::to_string(turn)));
        fixture.append(message("tool", std::string(3000, 'x')));
        fixture.append(message("assistant", "answer-" + std::to_string(turn)));
    }
    acecode::SessionTurnIndex index;
    const auto result = index.query(fixture.path.string(), 100);
    ASSERT_EQ(result.turns.size(), 30u);
    EXPECT_EQ(result.covered, std::filesystem::file_size(fixture.path));

    acecode::SessionHistoryRequest request;
    request.from_position = result.turns[7].position;
    const auto page = acecode::load_session_history_page(fixture.path.string(), request);
    ASSERT_FALSE(page.messages.empty());
    EXPECT_EQ(page.messages.front().offset, result.turns[7].position);
    EXPECT_EQ(page.messages.front().message.content, "question-7");
}

// 场景:会话继续聊,目录被再次查询。
// 期望:只读新追加的部分,新提问进列表,上一轮的回答摘要更新到最后一段。
TEST(SessionTurnIndex, ReadsOnlyAppendedRecords) {
    TurnFixture fixture;
    for (int turn = 0; turn < 20; ++turn) {
        fixture.append(message("user", "q" + std::to_string(turn)));
        fixture.append(message("tool", std::string(20000, 'x')));
        fixture.append(message("assistant", "先查一下"));
    }
    acecode::SessionTurnIndex index;
    ASSERT_EQ(index.query(fixture.path.string(), 100).total, 20u);

    fixture.append(message("assistant", "最终答复"));
    fixture.append(message("user", "追问"));
    const auto before = acecode::session_read_metrics();
    const auto result = index.query(fixture.path.string(), 100);
    const auto read = acecode::session_read_metrics() - before;
    ASSERT_EQ(result.total, 21u);
    EXPECT_EQ(result.turns[19].answer, "最终答复");
    EXPECT_EQ(result.turns[20].question, "追问");
    // 整份约 400 KB;一个扫描块 64 KiB 加两次文件头。
    EXPECT_LT(read.bytes, 100u * 1024u);
}

// 场景:写入方正写到一半,最后一行还没有换行。
// 期望:这一行留到下次,写完后正好计一次。
TEST(SessionTurnIndex, UnfinishedTailIsCountedOnceWhenComplete) {
    TurnFixture fixture;
    fixture.append(message("user", "第一问"));
    const auto line = acecode::serialize_message(message("user", "第二问"));
    std::ofstream(fixture.path, std::ios::binary | std::ios::app) << line.substr(0, line.size() / 2);
    acecode::SessionTurnIndex index;
    EXPECT_EQ(index.query(fixture.path.string(), 100).total, 1u);
    std::ofstream(fixture.path, std::ios::binary | std::ios::app) << line.substr(line.size() / 2) << "\n";
    EXPECT_EQ(index.query(fixture.path.string(), 100).total, 2u);
    EXPECT_EQ(index.query(fixture.path.string(), 100).total, 2u);
}

// 场景:用户编辑了一条消息,记录文件整份换掉。
// 期望:从头重读,不留下已经移出对话的提问。
TEST(SessionTurnIndex, ReplacedTranscriptIsReadAgain) {
    TurnFixture fixture;
    fixture.replace({message("user", "一"), message("assistant", "答"), message("user", "二"), message("user", "三")});
    acecode::SessionTurnIndex index;
    ASSERT_EQ(index.query(fixture.path.string(), 100).total, 3u);
    fixture.replace({message("user", "改过的第一问,比原来长很多"), message("assistant", "新的回答,也比原来长很多很多"),
                     message("user", "改过的第二问,同样比原来长")});
    const auto result = index.query(fixture.path.string(), 100);
    ASSERT_EQ(result.total, 2u);
    EXPECT_EQ(result.turns[0].question, "改过的第一问,比原来长很多");
}

// 场景:会话的轮数超过一次返回的上限。
// 期望:留最新的,总数照实给(圆点的序号靠它)。
TEST(SessionTurnIndex, LimitKeepsTheNewestAndReportsTheTotal) {
    TurnFixture fixture;
    for (int turn = 0; turn < 12; ++turn) fixture.append(message("user", "q" + std::to_string(turn)));
    acecode::SessionTurnIndex index;
    const auto result = index.query(fixture.path.string(), 5);
    EXPECT_EQ(result.total, 12u);
    ASSERT_EQ(result.turns.size(), 5u);
    EXPECT_EQ(result.turns.front().question, "q7");
    EXPECT_EQ(result.turns.back().question, "q11");
}

// 场景:多行、很长的中文提问;这一轮用 task_complete 结束。
// 期望:折成一行、截短后仍是合法 UTF-8;回答用总结,不用总结前后的正文;
//       用户消息带显示文本时用显示文本(技能展开、批注等正文是给模型看的)。
TEST(SessionTurnIndex, PreviewsAreOneLineAndPreferTheSummary) {
    TurnFixture fixture;
    std::string text = "  第一行\n\n第二行 ";
    for (int i = 0; i < 4000; ++i) text += "字";
    fixture.append(message("user", text));
    auto done = message("assistant", "我来收尾");
    done.tool_calls = nlohmann::json::array({{{"id", "c1"}, {"type", "function"},
        {"function", {{"name", "task_complete"}, {"arguments", R"({"summary":"已改好\n并验证"})"}}}}});
    fixture.append(done);
    fixture.append(message("assistant", "收尾之后的话"));
    auto shown = message("user", "给模型看的展开内容");
    shown.metadata = {{"display_text", "/review 看看这个"}};
    fixture.append(shown);

    acecode::SessionTurnIndex index;
    const auto result = index.query(fixture.path.string(), 100);
    ASSERT_EQ(result.turns.size(), 2u);
    const auto& question = result.turns[0].question;
    EXPECT_EQ(question.rfind("第一行 第二行 字", 0), 0u);
    EXPECT_LE(question.size(), 400u);
    EXPECT_TRUE(acecode::is_valid_utf8(question));
    EXPECT_EQ(result.turns[0].answer, "已改好 并验证");
    EXPECT_EQ(result.turns[1].question, "/review 看看这个");
}

// 场景:会话记录不存在。期望:空结果,不抛异常。
TEST(SessionTurnIndex, MissingTranscriptIsEmpty) {
    TurnFixture fixture;
    acecode::SessionTurnIndex index;
    const auto result = index.query((fixture.directory / "none.jsonl").string(), 100);
    EXPECT_TRUE(result.turns.empty());
    EXPECT_EQ(result.total, 0u);
}

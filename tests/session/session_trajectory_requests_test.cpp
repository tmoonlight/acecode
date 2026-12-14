#include "session/session_manager.hpp"
#include "session/session_storage.hpp"
#include "session/session_trajectory.hpp"
#include "session/session_trajectory_reader.hpp"
#include "session/session_trajectory_requests.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string message(const std::string& role, const std::string& content) {
    return json{{"role", role}, {"content", content}}.dump();
}

json as_array(const std::vector<std::string>& messages) {
    json array = json::array();
    for (const auto& text : messages) array.push_back(json::parse(text));
    return array;
}

std::vector<acecode::SessionTrajectoryRecord> requests_in(
    const std::vector<acecode::SessionTrajectoryRecord>& records) {
    std::vector<acecode::SessionTrajectoryRecord> found;
    for (const auto& record : records) {
        if (record.type == "model_request") found.push_back(record);
    }
    return found;
}

class TrajectoryRequestTest : public ::testing::Test {
protected:
    void SetUp() override {
        cwd_ = fs::temp_directory_path() /
            fs::path("acecode-trajectory-requests-" +
                     std::to_string(std::chrono::steady_clock::now()
                         .time_since_epoch().count()));
        fs::create_directories(cwd_);
        project_dir_ = acecode::SessionStorage::get_project_dir(
            acecode::path_to_utf8(cwd_));
        std::error_code ec;
        fs::remove_all(acecode::path_from_utf8(project_dir_), ec);
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(cwd_, ec);
        fs::remove_all(acecode::path_from_utf8(project_dir_), ec);
    }

    void start(acecode::SessionManager& manager) {
        manager.start_session(acecode::path_to_utf8(cwd_), "test", "model");
        acecode::ChatMessage first;
        first.role = "user";
        first.content = "start";
        manager.on_message(first);
    }

    fs::path cwd_;
    std::string project_dir_;
};

// 触发场景:一个长会话连续发 200 次模型请求,每次都带着到目前为止的全部历史
//(系统提示 20 KB、工具表 30 KB,每步新增两条约 500 字节的消息)。
// 期望:轨迹文件的体积跟「不重复的内容总量」同一个量级。
// 回归:旧实现每次请求把整份历史重写一遍,体积按步数的平方涨,用户反馈单个会话的
// trajectory.jsonl 到了 6.4 GB、整个数据目录 147 GB、磁盘被占满。这里 200 步在旧实现下
// 约 30 MB(200 次 × 50 KB 的提示与工具,再加上 200²/2 × 1 KB 的历史)。
// 阈值:不重复内容的 2 倍,再给每条请求 1 KB 的固定开销(步号、用量估算等字段);
// 实际约 1.1 倍,2 倍是给 JSON 转义和哈希标记留的余量,离旧实现的 100 倍以上很远。
TEST_F(TrajectoryRequestTest, FileGrowsWithNewContentNotWithHistoryLength) {
    acecode::SessionManager manager;
    start(manager);

    const std::string tools = json::array({json{
        {"name", "probe"}, {"description", std::string(30000, 't')}}}).dump();
    std::vector<std::string> history{message("system", std::string(20000, 's'))};
    std::size_t distinct_bytes = history.front().size() + tools.size();
    const int steps = 200;
    for (int step = 1; step <= steps; ++step) {
        for (int part = 0; part < 2; ++part) {
            history.push_back(message(
                part == 0 ? "assistant" : "tool",
                "step " + std::to_string(step) + " " + std::string(480, 'x')));
            distinct_bytes += history.back().size();
        }
        ASSERT_TRUE(manager.record_model_request(
            {{"step_index", step}}, history, tools));
    }
    const std::string path = manager.current_trajectory_path();
    manager.finalize();

    const auto file_bytes = fs::file_size(acecode::path_from_utf8(path));
    EXPECT_LT(file_bytes, 2 * distinct_bytes + steps * 1024u)
        << "distinct content " << distinct_bytes << " bytes";

    // 体积降下来不能以丢内容为代价:最后一次请求还原出来仍是完整的 401 条消息。
    const auto requests = requests_in(
        acecode::SessionTrajectoryStorage::load_all(path));
    ASSERT_EQ(requests.size(), static_cast<std::size_t>(steps));
    EXPECT_EQ(requests.back().payload["messages"], as_array(history));
    EXPECT_EQ(requests.back().payload["tools"], json::parse(tools));
    EXPECT_FALSE(requests.back().payload.contains("request_incomplete"));
}

// 触发场景:请求之间历史不只是在末尾追加 —— 中间一条旧消息被改写(工具输出被
// 裁剪)、上一轮注入的上下文挪到新的用户消息之前、工具表换了一版。
// 期望:每一次请求还原出来都与当时发出去的逐条相同,顺序也相同。
// 这是增量编码的正确性底线:省空间的办法是「相同的开头不再写 + 写过的内容只留
// 哈希」,任何一处对不上都会拼出一份实际没发过的请求。
TEST_F(TrajectoryRequestTest, EveryRequestRestoresExactlyWhatWasSent) {
    acecode::SessionManager manager;
    start(manager);

    const std::string tools_v1 = json::array({json{{"name", "a"}}}).dump();
    const std::string tools_v2 =
        json::array({json{{"name", "a"}}, json{{"name", "b"}}}).dump();
    const std::string system = message("system", "you are a probe");
    const std::string context = message("user", "<context>today</context>");
    const std::string user1 = message("user", "first question");
    const std::string long_output = message("tool", std::string(4000, 'o'));
    const std::string trimmed_output = message("tool", "[trimmed]");
    const std::string answer1 = message("assistant", "first answer");
    const std::string user2 = message("user", "second question");

    const std::vector<std::vector<std::string>> sent{
        {system, context, user1},
        {system, context, user1, long_output},
        {system, context, user1, long_output, answer1},
        // 上下文挪到第二个问题之前:从第 2 条起全部错位,但内容都写过。
        {system, user1, long_output, answer1, context, user2},
        // 旧的工具输出被裁剪:第 3 条变了,它后面的三条没变。
        {system, user1, trimmed_output, answer1, context, user2},
    };
    const std::vector<std::string> tools{
        tools_v1, tools_v1, tools_v1, tools_v2, tools_v2};
    for (std::size_t index = 0; index < sent.size(); ++index) {
        ASSERT_TRUE(manager.record_model_request(
            {{"step_index", index + 1}}, sent[index], tools[index]));
    }
    const std::string path = manager.current_trajectory_path();
    manager.finalize();

    const auto requests = requests_in(
        acecode::SessionTrajectoryStorage::load_all(path));
    ASSERT_EQ(requests.size(), sent.size());
    for (std::size_t index = 0; index < sent.size(); ++index) {
        SCOPED_TRACE("request " + std::to_string(index + 1));
        EXPECT_EQ(requests[index].payload["messages"], as_array(sent[index]));
        EXPECT_EQ(requests[index].payload["tools"], json::parse(tools[index]));
        EXPECT_EQ(requests[index].payload.value("messages_total", 0u),
                  sent[index].size());
        // 编码用的字段不外露,读到的就是旧格式。
        EXPECT_FALSE(requests[index].payload.contains("messages_base"));
        EXPECT_FALSE(requests[index].payload.contains("request_encoding"));
    }

    // 落盘的内容确实是增量的:4000 字节的工具输出全文在文件里只出现一次。
    std::ifstream input(acecode::path_from_utf8(path), std::ios::binary);
    const std::string content((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
    const std::string needle(4000, 'o');
    const auto first = content.find(needle);
    ASSERT_NE(first, std::string::npos);
    EXPECT_EQ(content.find(needle, first + needle.size()), std::string::npos);
}

// 触发场景:会话写了两次请求后进程退出,之后被另一个进程恢复并继续请求。
// 期望:恢复后的第一条请求自己带全量(不引用上一个进程写的任何内容),三条请求都能
// 还原;序号接着上一个进程往下排。
// 原因:写入端只记得本进程确认落盘的内容,重启后记忆清空,必须退回全量,否则恢复
// 后的请求会引用一条它其实没法核对的记录。
TEST_F(TrajectoryRequestTest, ResumedSessionStartsFromAFullRequest) {
    const std::string system = message("system", "prompt");
    const std::string user = message("user", "question");
    const std::string answer = message("assistant", "answer");
    const std::string tools = json::array({json{{"name", "a"}}}).dump();

    std::string session_id;
    std::string path;
    {
        acecode::SessionManager manager;
        start(manager);
        session_id = manager.current_session_id();
        ASSERT_TRUE(manager.record_model_request({{"step_index", 1}},
                                                 {system, user}, tools));
        ASSERT_TRUE(manager.record_model_request({{"step_index", 2}},
                                                 {system, user, answer}, tools));
        path = manager.current_trajectory_path();
        manager.finalize();
    }
    {
        acecode::SessionManager resumed;
        resumed.start_session(acecode::path_to_utf8(cwd_), "test", "model");
        ASSERT_FALSE(resumed.resume_session(session_id).empty());
        ASSERT_TRUE(resumed.record_model_request({{"step_index", 3}},
                                                 {system, user, answer}, tools));
        resumed.finalize();
    }

    std::vector<acecode::SessionTrajectoryRecord> stored;
    acecode::SessionTrajectoryStorage::scan(
        path, [&stored](acecode::SessionTrajectoryRecord& record) {
            stored.push_back(record);
            return true;
        });
    ASSERT_EQ(stored.size(), 3u);
    EXPECT_EQ(stored[1].payload.value("messages_base", 99), 2);
    EXPECT_EQ(stored[2].sequence, 3u);
    EXPECT_EQ(stored[2].payload.value("messages_base", 99), 0);
    ASSERT_EQ(stored[2].payload["messages"].size(), 3u);
    EXPECT_TRUE(stored[2].payload["messages"][0].is_object());
    EXPECT_TRUE(stored[2].payload.contains("tools"));

    const auto requests = requests_in(
        acecode::SessionTrajectoryStorage::load_all(path));
    ASSERT_EQ(requests.size(), 3u);
    EXPECT_EQ(requests[2].payload["messages"],
              as_array({system, user, answer}));
    EXPECT_FALSE(requests[2].payload.contains("request_incomplete"));
}

// 触发场景:文件里一条增量请求所依赖的上一条请求不见了(文件头被截掉、那一行损坏)。
// 期望:还原结果明确标成不完整,缺的位置用占位消息顶住,能认出来的消息留在原位;
// 不能悄悄把剩下的消息往前挪、拼成一份看起来完整的请求。
TEST(TrajectoryRequestHydratorTest, MissingBaseIsReportedNotGuessed) {
    acecode::TrajectoryRequestEncoder encoder;
    const std::string system = message("system", "prompt");
    const std::string user = message("user", "question");
    const std::string answer = message("assistant", "answer");
    auto first = encoder.prepare({{"step_index", 1}}, {system, user}, "");
    encoder.commit(std::move(first), 10);
    auto second =
        encoder.prepare({{"step_index", 2}}, {system, user, answer}, "");
    ASSERT_EQ(second.payload.value("messages_base", 0), 2);

    acecode::SessionTrajectoryRecord record;
    record.sequence = 11;
    record.timestamp_ms = 1;
    record.type = "model_request";
    record.payload = second.payload;

    acecode::TrajectoryRequestHydrator hydrator;
    hydrator.observe(record);
    const auto& snapshot = hydrator.current();
    EXPECT_TRUE(snapshot.incomplete);
    ASSERT_EQ(snapshot.messages.size(), 3u);
    EXPECT_TRUE(snapshot.messages[0]->value("missing", false));
    EXPECT_TRUE(snapshot.messages[1]->value("missing", false));
    EXPECT_EQ(*snapshot.messages[2], json::parse(answer));

    const auto payload = acecode::TrajectoryRequestHydrator::hydrate(
        record.payload, snapshot);
    EXPECT_TRUE(payload.value("request_incomplete", false));
}

// 触发场景:轨迹文件超过体积上限后写下的请求记录(只有条数,没有内容)。
// 期望:还原时沿用上一次请求的系统提示与工具表并标成不完整。
// 原因:轨迹页面靠比较相邻请求的系统提示判断「提示词变了」;把这条当成空提示,
// 页面会凭空多出一行「系统提示已更新」。
TEST(TrajectoryRequestHydratorTest, OmittedBodiesKeepThePreviousPrompt) {
    acecode::TrajectoryRequestEncoder encoder;
    const std::string system = message("system", "prompt");
    const std::string tools = json::array({json{{"name", "a"}}}).dump();
    auto first = encoder.prepare({{"step_index", 1}}, {system}, tools);

    acecode::SessionTrajectoryRecord full;
    full.sequence = 1;
    full.timestamp_ms = 1;
    full.type = "model_request";
    full.payload = first.payload;
    acecode::SessionTrajectoryRecord omitted = full;
    omitted.sequence = 2;
    omitted.payload =
        acecode::TrajectoryRequestEncoder::omitted({{"step_index", 2}}, 7);

    acecode::TrajectoryRequestHydrator hydrator;
    hydrator.observe(full);
    hydrator.observe(omitted);
    const auto payload = acecode::TrajectoryRequestHydrator::hydrate(
        omitted.payload, hydrator.current());
    EXPECT_TRUE(payload.value("request_incomplete", false));
    EXPECT_EQ(payload.value("messages_total", 0), 7);
    EXPECT_EQ(payload["messages"], as_array({system}));
    EXPECT_EQ(payload["tools"], json::parse(tools));
}

// 触发场景:轨迹页面取最后一页;文件里有 6 条请求,每条请求后跟一条别的记录。
// 期望:只返回最后 4 条记录并报告前面还有;每条 model_request 的 messages 只剩
// system / developer 消息、tools 是完整工具表、messages_total 是原本的条数;页外
// 的记录也都交给了 observer(去重要用它们的 id)。
// 原因:页面只用系统提示和工具表,把每条请求的全部历史都塞进响应,一页就是几十 MB。
TEST_F(TrajectoryRequestTest, WindowReturnsPromptOnlyRequests) {
    acecode::SessionManager manager;
    start(manager);
    const std::string system = message("system", "prompt");
    const std::string developer = message("developer", "rules");
    const std::string tools = json::array({json{{"name", "a"}}}).dump();
    std::vector<std::string> history{system, developer};
    for (int step = 1; step <= 6; ++step) {
        history.push_back(message("user", "turn " + std::to_string(step)));
        ASSERT_TRUE(manager.record_model_request(
            {{"step_index", step}}, history, tools));
        ASSERT_TRUE(manager.record_trajectory_event(
            "model_response", {{"step_index", step}}, 1000 + step));
    }
    const std::string path = manager.current_trajectory_path();
    manager.finalize();

    acecode::SessionTrajectoryWindowQuery query;
    query.tail = true;
    query.limit = 4;
    std::size_t observed = 0;
    const auto window = acecode::load_trajectory_window(
        path, query,
        [&observed](const acecode::SessionTrajectoryRecord&) { ++observed; });

    EXPECT_EQ(observed, 12u);
    EXPECT_TRUE(window.any_record);
    EXPECT_TRUE(window.has_older);
    EXPECT_EQ(window.latest_sequence, 12u);
    ASSERT_EQ(window.records.size(), 4u);
    EXPECT_EQ(window.records.front().sequence, 9u);
    const auto& last_request = window.records[2];
    ASSERT_EQ(last_request.type, "model_request");
    EXPECT_EQ(last_request.payload["messages"],
              as_array({system, developer}));
    EXPECT_EQ(last_request.payload.value("messages_total", 0), 8);
    EXPECT_EQ(last_request.payload["tools"], json::parse(tools));

    // 往前翻一页:before 是这一页第一条的序号。
    query.has_before = true;
    query.before = window.records.front().sequence;
    const auto older = acecode::load_trajectory_window(path, query);
    ASSERT_EQ(older.records.size(), 4u);
    EXPECT_EQ(older.records.back().sequence, 8u);
    EXPECT_TRUE(older.has_older);
}

// 触发场景:用户提交反馈,反馈包要带上「最近几次发给模型的请求原文」。
// 期望:取到的尾部里,最后一条请求带着完整的消息列表(包括最早的那条用户消息)和
// 工具表;上限收紧到只够放最后一条记录时,结果就只有那一条、并标记为已截断。
// 回归:文件改成增量之后,直接截文件尾部只能拿到最后几条新增的消息,看不到系统
// 提示和工具表,反馈包就失去了排查「到底发了什么」的用处。
TEST_F(TrajectoryRequestTest, HydratedTailCarriesTheWholeLatestRequest) {
    acecode::SessionManager manager;
    start(manager);
    const std::string tools = json::array({json{{"name", "probe-tool"}}}).dump();
    std::vector<std::string> history{
        message("system", "prompt-marker"),
        message("user", "earliest-question")};
    for (int step = 1; step <= 5; ++step) {
        history.push_back(message("assistant", "answer " + std::to_string(step)));
        ASSERT_TRUE(manager.record_model_request(
            {{"step_index", step}}, history, tools));
    }
    ASSERT_TRUE(manager.record_trajectory_event(
        "model_response", {{"content", "final"}}, 2000));
    const std::string path = manager.current_trajectory_path();
    manager.finalize();

    const auto whole = acecode::load_hydrated_trajectory_tail(path, 1 << 20);
    ASSERT_TRUE(whole.available);
    EXPECT_FALSE(whole.truncated);
    std::vector<json> lines;
    std::size_t begin = 0;
    while (begin < whole.text.size()) {
        const auto end = whole.text.find('\n', begin);
        ASSERT_NE(end, std::string::npos);
        lines.push_back(json::parse(whole.text.substr(begin, end - begin)));
        begin = end + 1;
    }
    ASSERT_EQ(lines.size(), 6u);
    const auto& last_request = lines[4];
    EXPECT_EQ(last_request["type"], "model_request");
    EXPECT_EQ(last_request["payload"]["messages"], as_array(history));
    EXPECT_EQ(last_request["payload"]["tools"], json::parse(tools));
    EXPECT_EQ(lines[5]["type"], "model_response");

    const std::size_t last_line = whole.text.size() -
        (whole.text.rfind('\n', whole.text.size() - 2) + 1);
    const auto tight = acecode::load_hydrated_trajectory_tail(path, last_line);
    EXPECT_TRUE(tight.truncated);
    EXPECT_EQ(tight.text, whole.text.substr(whole.text.size() - last_line));
}

} // namespace

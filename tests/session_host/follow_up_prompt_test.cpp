#include <gtest/gtest.h>

#include "session_host/follow_up_prompt.hpp"
#include "session_host/follow_up_prompt_service.hpp"
#include "session/session_serializer.hpp"
#include "session/turn_timing.hpp"

#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <random>

using namespace acecode;
namespace {
class FollowUpPromptTest : public testing::Test {
protected:
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("acecode-follow-up-" + std::to_string(std::random_device{}()) + ".jsonl");
    void TearDown() override { std::filesystem::remove(path); }
    void append(const ChatMessage& message) {
        std::ofstream file(path, std::ios::binary | std::ios::app);
        file << serialize_message(message) << '\n';
    }
    void turn(std::string id = "u1", std::string outcome = "completed", std::int64_t completed = 200) {
        ChatMessage user;
        user.role = "user"; user.uuid = id; user.content = "Implement the parser";
        append(user);
        ChatMessage assistant;
        assistant.role = "assistant"; assistant.content = "The parser is implemented; tests remain.";
        assistant.reasoning_content = "PRIVATE_REASONING";
        assistant.tool_calls = {{{"function", {{"name", "SECRET_TOOL"}, {"arguments", "PRIVATE_ARGS"}}}}};
        append(assistant);
        append(make_turn_timing_message({id, 100, completed, completed - 100, outcome}, ""));
    }
};

class PromptProvider final : public LlmProvider {
public:
    ChatResponse response;
    std::vector<ChatMessage> received;
    std::vector<ToolDef> received_tools;
    bool allowed = true;
    bool supports_tool_free_chat() const override { return allowed; }
    ChatResponse chat(const std::vector<ChatMessage>& messages, const std::vector<ToolDef>& tools) override {
        received = messages; received_tools = tools; return response;
    }
    void chat_stream(const std::vector<ChatMessage>&, const std::vector<ToolDef>&,
                     const StreamCallback&, std::atomic<bool>* = nullptr) override {}
    std::string name() const override { return "follow-up-test"; }
    bool is_authenticated() override { return true; }
    std::string model() const override { return "follow-up-test"; }
    void set_model(const std::string&) override {}
};
}

TEST_F(FollowUpPromptTest, LoadsStableCompletionWithoutHiddenContext) {
    turn();
    const auto context = read_follow_up_context(path.string());
    ASSERT_TRUE(context);
    EXPECT_EQ(context->completion_key, "u1:200");
    ASSERT_EQ(context->messages.size(), 2u);
    const auto messages = follow_up_messages(*context, "en-US");
    ASSERT_EQ(messages.size(), 2u);
    EXPECT_NE(messages[0].content.find("Write in English"), std::string::npos);
    EXPECT_EQ(messages[1].content.find("PRIVATE"), std::string::npos);
    EXPECT_EQ(messages[1].content.find("SECRET_TOOL"), std::string::npos);
}

TEST_F(FollowUpPromptTest, PendingUserSupersedesCompletedTurn) {
    turn();
    ChatMessage user;
    user.role = "user"; user.uuid = "u2"; user.content = "Continue";
    append(user);
    EXPECT_FALSE(read_follow_up_context(path.string()));
}

TEST_F(FollowUpPromptTest, AbortedAndErroredTurnsAreIneligible) {
    turn("u1", "aborted");
    EXPECT_FALSE(read_follow_up_context(path.string()));
    turn("u2", "error", 300);
    EXPECT_FALSE(read_follow_up_context(path.string()));
    turn("u3", "completed", 400);
    ASSERT_TRUE(read_follow_up_context(path.string()));
    EXPECT_EQ(read_follow_up_context(path.string())->completion_key, "u3:400");
}

TEST_F(FollowUpPromptTest, RejectsTruncatedAndMalformedTail) {
    turn();
    { std::ofstream file(path, std::ios::app); file << "not json\n"; }
    EXPECT_FALSE(read_follow_up_context(path.string()));
    turn("u2", "completed", 300);
    { std::ofstream file(path, std::ios::app); file << "{\"role\":\"user\""; }
    EXPECT_FALSE(read_follow_up_context(path.string()));
}

TEST_F(FollowUpPromptTest, BoundsLargeHistoryAndVisibleMessageLengths) {
    { std::ofstream file(path, std::ios::binary); file << std::string(3 * 1024 * 1024, 'x') << '\n'; }
    for (int i = 0; i < 15; ++i) turn("u" + std::to_string(i), "completed", 200 + i);
    const auto context = read_follow_up_context(path.string());
    ASSERT_TRUE(context);
    EXPECT_EQ(context->completion_key, "u14:214");
    EXPECT_EQ(context->messages.size(), 12u);
    ChatMessage long_message;
    long_message.role = "assistant"; long_message.content = std::string(10000, 'a');
    append(long_message);
    EXPECT_LE(read_follow_up_context(path.string())->messages.back()["text"].get<std::string>().size(), 2400u);
}

TEST_F(FollowUpPromptTest, SupportsToolOnlyCompletionAndNullMetadata) {
    ChatMessage user;
    user.role = "user"; user.uuid = "u1"; user.content = "Do the task";
    append(user);
    ChatMessage tool;
    tool.role = "tool"; tool.content = "PRIVATE_FILE_CONTENT";
    tool.metadata = {{"tool_summary", {{"action", "Completed"}, {"object", "implementation"}}}};
    append(tool);
    append(make_turn_timing_message({"u1", 100, 200, 100, "completed"}, ""));
    const auto context = read_follow_up_context(path.string());
    ASSERT_TRUE(context);
    EXPECT_EQ(context->messages.size(), 2u);
    EXPECT_EQ(context->messages.dump().find("PRIVATE_FILE_CONTENT"), std::string::npos);
}

TEST(FollowUpPrompt, StrictResponseValidation) {
    EXPECT_EQ(parse_follow_up_prompt(R"({"prompt":"Run the tests."})"), "Run the tests.");
    EXPECT_EQ(parse_follow_up_prompt(R"({"prompt":""})"), "");
    EXPECT_FALSE(parse_follow_up_prompt("Run the tests."));
    EXPECT_FALSE(parse_follow_up_prompt(R"({"prompt":["Run tests"]})"));
    EXPECT_FALSE(parse_follow_up_prompt(R"({"prompt":"First\nSecond"})"));
    EXPECT_FALSE(parse_follow_up_prompt(nlohmann::json{{"prompt", std::string(641, 'x')}}.dump()));
}

TEST_F(FollowUpPromptTest, GenerationUsesToolFreeRequestAndRejectsToolCalls) {
    turn();
    PromptProvider provider;
    provider.response.content = R"({"prompt":"Run the tests."})";
    const auto context = *read_follow_up_context(path.string());
    EXPECT_EQ(generate_follow_up_prompt(provider, context, "en-US"), "Run the tests.");
    EXPECT_TRUE(provider.received_tools.empty());
    ASSERT_EQ(provider.received.size(), 2u);
    provider.response.tool_calls.push_back({"call1", "shell", "{}"});
    EXPECT_FALSE(generate_follow_up_prompt(provider, context, "en-US"));
}

TEST_F(FollowUpPromptTest, CancellationAndNativeRuntimeNeverStartRequest) {
    turn();
    PromptProvider provider;
    const auto context = *read_follow_up_context(path.string());
    std::atomic<bool> cancelled{true};
    EXPECT_FALSE(generate_follow_up_prompt(provider, context, "en-US", &cancelled));
    EXPECT_TRUE(provider.received.empty());
    provider.allowed = false;
    EXPECT_FALSE(generate_follow_up_prompt(provider, context, "en-US"));
    EXPECT_TRUE(provider.received.empty());
}

namespace {
// 假的生成器:记录调用次数,可以卡住(模拟模型还在生成)和在生成途中插入动作。
struct FakeFollowUpGenerator {
    std::mutex mu;
    std::condition_variable cv;
    int calls = 0;
    bool release = true;
    std::function<void()> during;
    std::string prompt = "Run the parser tests.";

    FollowUpPromptService::Generator generator() {
        return [this](const AppConfig&, const std::string&, const FollowUpContext&,
                      std::shared_ptr<const std::atomic<bool>>) -> std::optional<std::string> {
            std::unique_lock<std::mutex> lock(mu);
            ++calls;
            cv.notify_all();
            cv.wait(lock, [this] { return release; });
            if (during) during();
            return prompt;
        };
    }
    bool wait_calls(int expected) {
        std::unique_lock<std::mutex> lock(mu);
        return cv.wait_for(lock, std::chrono::seconds(5), [&] { return calls >= expected; });
    }
    void open() {
        { std::lock_guard<std::mutex> lock(mu); release = true; }
        cv.notify_all();
    }
    int count() {
        std::lock_guard<std::mutex> lock(mu);
        return calls;
    }
};

class FollowUpServiceTest : public FollowUpPromptTest {
protected:
    std::filesystem::path store = std::filesystem::temp_directory_path() /
        ("acecode-follow-up-store-" + std::to_string(std::random_device{}()) + ".sqlite3");
    FakeFollowUpGenerator fake;
    void TearDown() override {
        FollowUpPromptTest::TearDown();
        std::error_code ec;
        std::filesystem::remove(store, ec);
    }
    FollowUpGenerationRequest request() const {
        return {"s1", path.string(), "model", std::make_shared<AppConfig>()};
    }
    void user_turn(const std::string& id, std::int64_t completed, nlohmann::json metadata = nlohmann::json::object()) {
        ChatMessage user;
        user.role = "user"; user.uuid = id; user.content = "Next request"; user.metadata = std::move(metadata);
        append(user);
        ChatMessage assistant;
        assistant.role = "assistant"; assistant.content = "Done.";
        append(assistant);
        append(make_turn_timing_message({id, completed - 100, completed, 100, "completed"}, ""));
    }
};
} // namespace

// 场景:同一个会话先后存两次预测,第二次是更早的回合(两个 daemon 或乱序完成)。
// 期望:只按回合标识精确命中;较早回合不覆盖较新回合;模型说「没有合适的下一句」
// 存的空串也算有结果(打开会话时不必再生成)。
TEST_F(FollowUpServiceTest, StoreKeepsNewestCompletionPerSession) {
    const FollowUpPromptStore db(store.string());
    EXPECT_FALSE(db.find("s1", "u1:200"));
    ASSERT_TRUE(db.save("s1", "u2:300", "newer", 1000));
    ASSERT_TRUE(db.save("s1", "u1:200", "older", 1001));
    EXPECT_EQ(db.find("s1", "u2:300"), "newer");
    EXPECT_FALSE(db.find("s1", "u1:200"));
    ASSERT_TRUE(db.save("s2", "u9:900", "", 1002));
    ASSERT_TRUE(db.find("s2", "u9:900"));
    EXPECT_EQ(*db.find("s2", "u9:900"), "");
}

// 场景:回合正常结束,生成一次预测;之后多次打开这个会话,以及 daemon 重启后再打开。
// 期望:模型只调用一次;打开会话(lookup)读存盘结果,回合标识不一致时返回空。
// 回归:原来点开历史会话就会重新调模型生成预测,什么都不做也在扣费。
TEST_F(FollowUpServiceTest, GeneratesOncePerTurnAndReopeningReadsStoredPrompt) {
    turn();
    {
        FollowUpPromptService service(store.string(), fake.generator());
        service.start(request());
        EXPECT_EQ(service.lookup("s1", "u1:200", std::chrono::seconds(5)), "Run the parser tests.");
        service.start(request()); // 同一个回合重复报结束
        EXPECT_EQ(service.lookup("s1", "u1:200", std::chrono::seconds(5)), "Run the parser tests.");
        EXPECT_EQ(service.lookup("s1", "u0:100", std::chrono::milliseconds(0)), "");
    }
    EXPECT_EQ(fake.count(), 1);
    FakeFollowUpGenerator never;
    FollowUpPromptService restarted(store.string(), never.generator());
    EXPECT_EQ(restarted.lookup("s1", "u1:200", std::chrono::milliseconds(0)), "Run the parser tests.");
    EXPECT_EQ(never.count(), 0);
}

// 场景:回合由消息通道(QQ / 微信等)发来,回复发回那边。
// 期望:不生成预测(网页输入框用不上),也不调用模型。
TEST_F(FollowUpServiceTest, ChannelTurnIsNotPredicted) {
    user_turn("u1", 200, {{"channel", {{"platform", "qq"}}}});
    ASSERT_TRUE(read_follow_up_context(path.string())->channel_input);
    FollowUpPromptService service(store.string(), fake.generator());
    service.start(request());
    EXPECT_EQ(service.lookup("s1", "u1:200", std::chrono::seconds(5)), "");
    EXPECT_EQ(fake.count(), 0);
}

// 场景:回合刚结束,前端马上来取预测,此时模型还在生成。
// 期望:取预测的请求等到这一回合生成完再返回结果,而不是先返回空。
TEST_F(FollowUpServiceTest, LookupWaitsForTheTurnThatIsStillGenerating) {
    turn();
    fake.release = false;
    FollowUpPromptService service(store.string(), fake.generator());
    service.start(request());
    ASSERT_TRUE(fake.wait_calls(1));
    auto pending = std::async(std::launch::async, [&service] {
        return service.lookup("s1", "u1:200", std::chrono::seconds(5));
    });
    EXPECT_EQ(pending.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);
    fake.open();
    EXPECT_EQ(pending.get(), "Run the parser tests.");
}

// 场景:生成期间用户又发了一条消息(新回合已经开始)。
// 期望:旧回合的预测不再存盘;取旧回合标识得到空。
TEST_F(FollowUpServiceTest, NewUserInputDuringGenerationDiscardsResult) {
    turn();
    fake.during = [this] {
        ChatMessage user;
        user.role = "user"; user.uuid = "u2"; user.content = "Different task";
        append(user);
    };
    FollowUpPromptService service(store.string(), fake.generator());
    service.start(request());
    EXPECT_EQ(service.lookup("s1", "u1:200", std::chrono::seconds(5)), "");
    EXPECT_EQ(fake.count(), 1);
    EXPECT_FALSE(FollowUpPromptStore(store.string()).find("s1", "u1:200"));
}

// 场景:上一回合的预测还在生成,下一回合已经结束(很短的回合)。
// 期望:生成完后按最新回合再补一次,最终存的是最新回合的预测。
TEST_F(FollowUpServiceTest, TurnEndingDuringGenerationIsPredictedAfterwards) {
    turn();
    fake.release = false;
    FollowUpPromptService service(store.string(), fake.generator());
    service.start(request());
    ASSERT_TRUE(fake.wait_calls(1));
    user_turn("u2", 300);
    service.start(request());
    fake.open();
    EXPECT_EQ(service.lookup("s1", "u2:300", std::chrono::seconds(5)), "Run the parser tests.");
    EXPECT_EQ(fake.count(), 2);
}

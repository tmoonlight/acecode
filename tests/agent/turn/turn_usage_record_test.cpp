#include "test_support/agent/agent_loop_fixture.hpp"
#include "test_support/agent/stub_provider.hpp"
#include <gtest/gtest.h>

#include "agent/agent_loop.hpp"
#include "llm/message_predicates.hpp"
#include "permissions/permissions.hpp"
#include "session/session_manager.hpp"
#include "session/session_storage.hpp"
#include "session/turn_timing.hpp"
#include "session/turn_usage.hpp"
#include "tool/background_tasks.hpp"
#include "tool/tool_executor.hpp"
#include "utils/time.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// 每个回合消耗的 token 与用到的模型怎么落盘、怎么随 done 事件送到页面
// (web/src/lib/turnUsage.js 画在回复末尾)。

using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

class UsageHarness {
public:
    explicit UsageHarness(const std::string& hint, const std::string& preset = {})
        : cwd_(fs::temp_directory_path() /
               ("acecode_turn_usage_" + hint + "_" + std::to_string(std::random_device{}()))) {
        fs::create_directories(cwd_);
        sm_->start_session(cwd_.string(), "stub", "stub-1", "sid-usage-" + hint);
        if (!preset.empty()) sm_->set_active_provider("stub", "stub-1", preset);
        acecode::ToolImpl probe;
        probe.definition.name = "probe";
        probe.definition.description = "Test probe";
        probe.definition.parameters = {{"type", "object"}, {"properties", nlohmann::json::object()}};
        probe.is_read_only = true;
        probe.execute = [this](const std::string&, const acecode::ToolContext&) {
            if (on_probe) on_probe();
            return acecode::ToolResult{"probe ok", true};
        };
        tools_.register_tool(std::move(probe));
        auto accessor = [this]() -> std::shared_ptr<acecode::LlmProvider> { return provider_; };
        loop_ = std::make_unique<acecode::AgentLoop>(
            acecode_test::AgentLoopFixture::dependencies(accessor, tools_, {}, permissions_, sm_.get()),
            acecode_test::AgentLoopFixture::configuration(cwd_.string()));
        subscription_ = loop_->events().subscribe([this](const acecode::SessionEvent& event) {
            if (event.kind != acecode::SessionEventKind::Done) return;
            std::lock_guard<std::mutex> lock(done_mu_);
            done_.push_back(event.payload);
        });
        loop_->start();
    }

    ~UsageHarness() {
        loop_->events().unsubscribe(subscription_);
        loop_.reset();
        sm_.reset();
        std::error_code ec;
        fs::remove_all(cwd_, ec);
        fs::remove_all(acecode::SessionStorage::get_project_dir(cwd_.string()), ec);
    }

    acecode::AgentLoop& loop() { return *loop_; }
    acecode_test::StubLlmProvider& provider() { return *provider_; }
    // 在提交回合之前设置,之后只由工具线程读取。
    std::function<void()> on_probe;

    void push_step(const std::string& tool, const std::string& text, int prompt, int completion, int cached) {
        std::vector<acecode::StreamEvent> events;
        acecode::StreamEvent output;
        if (tool.empty()) {
            output.type = acecode::StreamEventType::Delta;
            output.content = text;
        } else {
            output.type = acecode::StreamEventType::ToolCall;
            output.tool_call = {"call-" + std::to_string(prompt), tool, "{}"};
        }
        events.push_back(std::move(output));
        acecode::StreamEvent usage;
        usage.type = acecode::StreamEventType::Usage;
        usage.usage.prompt_tokens = prompt;
        usage.usage.completion_tokens = completion;
        usage.usage.total_tokens = prompt + completion;
        usage.usage.cache_read_tokens = cached;
        usage.usage.has_data = true;
        events.push_back(std::move(usage));
        acecode::StreamEvent done;
        done.type = acecode::StreamEventType::Done;
        done.finish_reason = tool.empty() ? "stop" : "tool_calls";
        events.push_back(std::move(done));
        provider_->push_events(std::move(events));
    }

    bool wait_done(std::size_t count) {
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (done().size() < count && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(2ms);
        }
        return done().size() >= count;
    }
    std::vector<nlohmann::json> done() {
        std::lock_guard<std::mutex> lock(done_mu_);
        return done_;
    }
    std::vector<acecode::ChatMessage> persisted() { return sm_->load_active_messages(); }

private:
    fs::path cwd_;
    std::shared_ptr<acecode_test::StubLlmProvider> provider_ =
        std::make_shared<acecode_test::StubLlmProvider>();
    acecode::ToolExecutor tools_;
    acecode::PermissionManager permissions_;
    std::unique_ptr<acecode::SessionManager> sm_ = std::make_unique<acecode::SessionManager>();
    std::unique_ptr<acecode::AgentLoop> loop_;
    std::mutex done_mu_;
    std::vector<nlohmann::json> done_;
    acecode::EventDispatcher::SubscriptionId subscription_ = 0;
};

std::vector<acecode::ChatMessage> with_usage(const std::vector<acecode::ChatMessage>& messages) {
    std::vector<acecode::ChatMessage> out;
    for (const auto& message : messages) {
        if (message.metadata.is_object() && message.metadata.contains("turn_usage")) out.push_back(message);
    }
    return out;
}

} // namespace

// 场景:用户提问,模型先调一次工具再回答,两步都报了用量;会话用的是名为「我的模型」的预设。
// 期望:落盘的计时记录上带两步之和与模型(预设名 + 真实模型 id),done 事件里是同一份内容;
//       不另外多落一条记录。
TEST(TurnUsageRecord, UserTurnStoresSummedUsageAndModelOnItsTimingRecord) {
    UsageHarness h("user", "我的模型");
    h.push_step("probe", "", 1000, 20, 800);
    h.push_step("", "answer", 1100, 30, 1000);
    h.loop().submit("question");
    ASSERT_TRUE(h.wait_done(1));

    const auto records = with_usage(h.persisted());
    ASSERT_EQ(records.size(), 1u);
    EXPECT_TRUE(acecode::is_turn_timing_message(records[0]));
    EXPECT_FALSE(acecode::is_turn_usage_message(records[0]));
    const auto& usage = records[0].metadata.at("turn_usage");
    EXPECT_EQ(usage.at("total_tokens"), 2150);
    EXPECT_EQ(usage.at("prompt_tokens"), 2100);
    EXPECT_EQ(usage.at("completion_tokens"), 50);
    EXPECT_EQ(usage.at("cache_read_tokens"), 1800);
    EXPECT_EQ(usage.at("has_data"), true);
    EXPECT_EQ(usage.at("models"), nlohmann::json::array(
        {{{"provider", "stub"}, {"model", "stub-1"}, {"name", "我的模型"}}}));
    EXPECT_EQ(usage.at("user_message_uuid"), h.persisted().front().uuid);
    EXPECT_EQ(usage.at("turn_id"), usage.at("user_message_uuid"));
    EXPECT_EQ(h.done()[0].at("turn_usage"), usage);
}

// 场景:工具执行期间会话切到了别的模型,同一回合后一步由新模型回答。
// 期望:两个模型按使用顺序都列出来;切换之后预设名已经不描述前一个模型,不能张冠李戴。
TEST(TurnUsageRecord, ModelSwitchedDuringTheTurnListsBothModelsInOrder) {
    UsageHarness h("switch");
    h.push_step("probe", "", 100, 10, 0);
    h.push_step("", "answer", 120, 10, 0);
    h.on_probe = [&h] { h.provider().set_model("stub-2"); };
    h.loop().submit("question");
    ASSERT_TRUE(h.wait_done(1));

    const auto records = with_usage(h.persisted());
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].metadata.at("turn_usage").at("models"), nlohmann::json::array({
        {{"provider", "stub"}, {"model", "stub-1"}},
        {{"provider", "stub"}, {"model", "stub-2"}},
    }));
}

// 场景:用户的回合结束后,后台命令跑完,叫醒空闲的会话又开了一个回合。
// 期望:这个回合的用量单独落一条仅转录记录,没有提问编号;不写计时记录(它表示「用户的回合
//       结束了」,预测消息据此生成);这条记录不进入之后发给模型的历史。
TEST(TurnUsageRecord, BackgroundWakeTurnStoresItsOwnTranscriptOnlyRecord) {
    UsageHarness h("wake");
    h.push_step("", "first", 100, 10, 0);
    h.loop().submit("question");
    ASSERT_TRUE(h.wait_done(1));

    h.push_step("", "woken", 200, 20, 0);
    acecode::BackgroundNotice notice;
    notice.task_id = "bg";
    notice.text = "<background-task id=\"bg\">\ndone\n</background-task>";
    const auto now = acecode::utils::now_epoch_ms();
    notice.metadata = {{"id", "bg"}, {"kind", "shell"}, {"state", "completed"}, {"event", "finished"},
                       {"started_at_ms", now - 1000}, {"notified_at_ms", now}};
    notice.trigger_turn = true;
    h.loop().deliver_background_notice(std::move(notice));
    ASSERT_TRUE(h.wait_done(2));

    const auto records = with_usage(h.persisted());
    ASSERT_EQ(records.size(), 2u);
    EXPECT_TRUE(acecode::is_turn_timing_message(records[0]));
    EXPECT_TRUE(acecode::is_turn_usage_message(records[1]));
    EXPECT_FALSE(acecode::is_turn_timing_message(records[1]));
    EXPECT_TRUE(records[1].metadata.value("transcript_only", false));
    const auto& usage = records[1].metadata.at("turn_usage");
    EXPECT_EQ(usage.at("total_tokens"), 220);
    EXPECT_FALSE(usage.contains("user_message_uuid"));
    EXPECT_EQ(h.done()[1].at("turn_usage"), usage);

    h.push_step("", "third", 300, 30, 0);
    h.loop().submit("next question");
    ASSERT_TRUE(h.wait_done(3));
    for (const auto& message : h.provider().messages_for_turn(h.provider().turn_count() - 1)) {
        EXPECT_EQ(message.content.find("[Turn usage]"), std::string::npos);
        EXPECT_FALSE(message.metadata.is_object() && message.metadata.contains("turn_usage"));
    }
}

// 场景:模型已经调过一次工具(产生了用量),工具执行期间用户点了停止。
// 期望:停止的回合同样记下已经花掉的用量,并随 done 事件当场送到页面(计时记录只在正常
//       结束时补拉,停止的回合只能靠它)。
TEST(TurnUsageRecord, AbortedTurnKeepsTheUsageAlreadySpent) {
    UsageHarness h("abort");
    h.push_step("probe", "", 500, 5, 0);
    h.on_probe = [&h] { h.loop().abort(); };
    h.loop().submit("question");
    ASSERT_TRUE(h.wait_done(1));

    const auto records = with_usage(h.persisted());
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].metadata.at("turn_timing").at("status"), "aborted");
    EXPECT_EQ(records[0].metadata.at("turn_usage").at("total_tokens"), 505);
    EXPECT_EQ(h.done()[0].at("outcome"), "aborted");
    EXPECT_EQ(h.done()[0].at("turn_usage"), records[0].metadata.at("turn_usage"));
}

// 场景:模型一个字没回就报错,没有产生任何用量。
// 期望:照常写计时记录,但不带用量,页面上就不显示「共消耗 0」。
TEST(TurnUsageRecord, TurnWithoutUsageStoresNone) {
    UsageHarness h("error");
    acecode::ProviderErrorInfo error;
    error.kind = acecode::ProviderErrorKind::Http;
    error.status_code = 401;
    error.display_message = "unauthorized";
    h.provider().push_error(error);
    h.loop().submit("question");
    ASSERT_TRUE(h.wait_done(1));

    EXPECT_TRUE(with_usage(h.persisted()).empty());
    EXPECT_FALSE(h.done()[0].contains("turn_usage"));
}

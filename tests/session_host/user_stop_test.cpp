// 用户停止会话(SessionRegistry::stop_by_user,LocalSessionClient::abort 的实现)。
//
// 网页停止按钮、消息通道 /stop、后台任务面板里停子代理都走这一个入口。覆盖:
//   - 停主会话连带停后台子代理,主会话自己的后台命令继续跑;
//   - 单独停子代理时,父会话的通知写明是用户停的,并且不叫醒父会话;
//   - 被停的子代理启动的后台命令一起停,子代理不会被命令的结束重新叫醒。

#include <gtest/gtest.h>

#include "agent/agent_loop.hpp"
#include "config/config.hpp"
#include "llm/message_predicates.hpp"
#include "permissions/permissions.hpp"
#include "session/session_manager.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "session_host/tools/spawn_subagent_tool.hpp"
#include "tool/background_tasks.hpp"
#include "tool/tool_executor.hpp"
#include "utils/utf8_path.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
const std::string kLongCommand = "ping -n 30 127.0.0.1 >nul";
#else
const std::string kLongCommand = "sleep 30";
#endif

// 每次请求都卡住,直到回合被中止;请求数用来判断有没有多开回合。
class BlockingProvider : public acecode::LlmProvider {
public:
    acecode::ChatResponse chat(const std::vector<acecode::ChatMessage>&,
                               const std::vector<acecode::ToolDef>&) override {
        return {};
    }
    void chat_stream(const std::vector<acecode::ChatMessage>&, const std::vector<acecode::ToolDef>&,
                     const acecode::StreamCallback& callback, std::atomic<bool>* abort_flag) override {
        ++requests;
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        while (!(abort_flag && abort_flag->load()) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(2ms);
        }
        acecode::StreamEvent done;
        done.type = acecode::StreamEventType::Done;
        callback(done);
    }
    std::string name() const override { return "blocking-stub"; }
    bool is_authenticated() override { return true; }
    std::string model() const override { return "blocking-stub"; }
    void set_model(const std::string&) override {}

    std::atomic<int> requests{0};
};

bool wait_until(const std::function<bool()>& ready, std::chrono::milliseconds timeout = 15s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!ready() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
    return ready();
}

class UserStopTest : public testing::Test {
protected:
    void SetUp() override {
        cwd = fs::temp_directory_path() / ("acecode_user_stop_" + std::to_string(std::random_device{}()));
        fs::create_directories(cwd);
        acecode::SessionRegistryDeps deps;
        deps.provider_accessor = [p = provider] { return std::shared_ptr<acecode::LlmProvider>(p); };
        deps.tools = &tools;
        deps.cwd = acecode::path_to_utf8(cwd);
        deps.template_permissions = &permissions;
        deps.auto_title_generator = [](const std::string&) { return std::optional<std::string>{"title"}; };
        registry = std::make_unique<acecode::SessionRegistry>(std::move(deps));
        client = std::make_unique<acecode::LocalSessionClient>(*registry);
        auto subagents = std::make_shared<acecode::SubagentToolDeps>();
        subagents->registry = registry.get();
        subagents->client = client.get();
        subagents->config = &config;
        tools.register_tool(acecode::create_spawn_subagent_tool(subagents));
        acecode::SessionOptions options;
        options.cwd = acecode::path_to_utf8(cwd);
        main = registry->acquire(registry->create(options));
    }

    void TearDown() override {
        child.reset();
        main.reset();
        client.reset();
        registry->shutdown_all();
        registry.reset();
        std::error_code ec;
        fs::remove_all(cwd, ec);
    }

    // 主会话派一个后台子代理(wait=false),等它真的跑起来。
    void spawn_child() {
        acecode::ToolContext ctx;
        ctx.cwd = acecode::path_to_utf8(cwd);
        ctx.session_manager = main->sm.get();
        ctx.background_tasks = &main->loop->background_tasks();
        const int before = provider->requests.load();
        const auto result = tools.execute("spawn_subagent", R"({"prompt":"work","wait":false})", ctx);
        ASSERT_TRUE(result.success) << result.output;
        child = registry->acquire(result.metadata.value("subagent_session_id", std::string{}));
        ASSERT_NE(child, nullptr);
        ASSERT_TRUE(wait_until([&] { return provider->requests.load() > before; }));
    }

    std::string start_command(acecode::SessionEntry& owner) {
        acecode::BackgroundTaskRegistry::ShellStart start;
        start.spec.command = kLongCommand;
        start.spec.cwd = acecode::path_to_utf8(cwd);
        start.title = kLongCommand;
        start.output_dir = acecode::path_to_utf8(cwd / "background");
        acecode::ShellLaunchFailure failure;
        const std::string id = owner.loop->background_tasks().start_shell(std::move(start), failure);
        EXPECT_FALSE(id.empty()) << failure.message;
        return id;
    }

    static std::vector<acecode::ChatMessage> notices(acecode::SessionEntry& entry) {
        std::vector<acecode::ChatMessage> out;
        for (auto& message : entry.sm->load_active_messages()) {
            if (acecode::is_background_task_message(message)) out.push_back(std::move(message));
        }
        return out;
    }

    fs::path cwd;
    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    acecode::AppConfig config;
    std::shared_ptr<BlockingProvider> provider = std::make_shared<BlockingProvider>();
    std::unique_ptr<acecode::SessionRegistry> registry;
    std::unique_ptr<acecode::LocalSessionClient> client;
    std::shared_ptr<acecode::SessionEntry> main;
    std::shared_ptr<acecode::SessionEntry> child;
};

} // namespace

// 场景:主会话正在跑,后台有一个子代理和一条后台命令;用户按停止。
// 期望:回合和子代理都停下,后台命令继续跑(用户拍板:子代理要停,后台命令不用停);子代理被停的
// 通知只写进记录,不会把刚停下的主会话又叫起来。
TEST_F(UserStopTest, StoppingTheMainSessionStopsItsSubagentsButNotItsCommands) {
    const std::string command = start_command(*main);
    spawn_child();
    main->loop->submit("main work");
    ASSERT_TRUE(wait_until([&] { return provider->requests.load() == 2; }));

    client->abort(main->id);
    ASSERT_TRUE(wait_until([&] { return !child->loop->is_busy() && !main->loop->is_busy(); }));
    ASSERT_TRUE(wait_until([&] { return notices(*main).size() == 1; }));
    std::this_thread::sleep_for(200ms);
    EXPECT_EQ(provider->requests.load(), 2);

    const auto notice = notices(*main).front();
    EXPECT_TRUE(acecode::is_recorded_background_notice(notice.metadata));
    EXPECT_EQ(notice.metadata["background_task"].value("stop_reason", std::string{}), "work_stopped");
    EXPECT_NE(notice.content.find(child->id), std::string::npos);
    EXPECT_NE(notice.content.find("The user stopped your work"), std::string::npos);
    EXPECT_EQ(main->loop->background_tasks().find(command)->state, acecode::BackgroundTaskState::Running);
}

// 场景:用户在后台任务面板里单独停一个子代理(页面对子会话发 abort),子代理自己还挂着一条后台命令。
// 期望:子代理连同它的命令一起停,命令的结束不会把它重新叫醒(回归:以前命令还在跑,父会话一直
// 等不到它停下,命令一结束子代理又接着干);父会话记下「用户停的」,不开新回合。
TEST_F(UserStopTest, StoppingOneSubagentStopsItsCommandsAndLeavesTheParentIdle) {
    spawn_child();
    const std::string command = start_command(*child);

    client->abort(child->id);
    ASSERT_TRUE(wait_until([&] { return notices(*main).size() == 1; }));
    std::this_thread::sleep_for(200ms);
    EXPECT_EQ(provider->requests.load(), 1);
    EXPECT_FALSE(main->loop->is_busy());
    EXPECT_FALSE(child->loop->is_busy());
    EXPECT_EQ(child->loop->background_tasks().find(command)->state, acecode::BackgroundTaskState::Stopped);

    const auto notice = notices(*main).front();
    EXPECT_EQ(notice.metadata["background_task"].value("stop_reason", std::string{}), "user");
    EXPECT_NE(notice.content.find("The user stopped it before it finished"), std::string::npos);
    EXPECT_EQ(notice.content.find("stopped your work"), std::string::npos);
}

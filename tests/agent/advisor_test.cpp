#include <gtest/gtest.h>

#include "agent/advisor/advisor.hpp"
#include "permissions/permissions.hpp"
#include "session/session_manager.hpp"
#include "test_support/agent/agent_loop_fixture.hpp"
#include "test_support/agent/stub_provider.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "tool/advisor_tool.hpp"
#include "utils/abandonable_call.hpp"

#include <algorithm>
#include <chrono>
#include <future>
#include <thread>

namespace acecode::agent {
namespace {
using namespace std::chrono_literals;

class Reviewer : public acecode_test::StubLlmProvider {
public:
    ChatResponse chat_with_options(const std::vector<ChatMessage>& messages,
                                   const std::vector<ToolDef>& tools, const ChatRequestOptions& options,
                                   const std::atomic<bool>* abort) override {
        ++calls;
        asked = messages.back().content;
        has_tools = !tools.empty();
        key = options.prompt_cache_key;
        if (block) {
            started.set_value();
            while (!abort->load()) std::this_thread::sleep_for(1ms);
        }
        ChatResponse response;
        response.content = "Check the failing test first";
        response.usage.has_data = true;
        response.usage.prompt_tokens = 71;
        response.usage.completion_tokens = 5;
        if (bad) response.tool_calls.push_back({"bad", "bash", "{}"});
        return response;
    }
    int calls = 0;
    bool has_tools = false, block = false, bad = false;
    std::string asked, key;
    std::promise<void> started;
};

TEST(Advisor, ScopeBudgetAndNoExecution) {
    auto model = std::make_shared<Reviewer>();
    AdvisorTurn turn(model, "Reviewer", false);
    std::atomic<bool> abort{false};
    std::vector<ChatMessage> history(3);
    history[0].role = "system";
    history[0].content = "system context";
    history[1].role = "user";
    history[1].content = "original task";
    history[2].role = "tool";
    history[2].content = std::string(50000, 'x') + "test failed";
    history[2].reasoning_content = "private";
    history[2].content_parts = {{{"type", "image"}, {"data", "base64"}}};
    auto result = turn.consult(history, "draft plan", "session", abort);
    EXPECT_TRUE(result.success);
    EXPECT_EQ(result.metadata["advisor_usage"]["input_tokens"], 71);
    EXPECT_EQ(model->key, "session/advisor");
    EXPECT_FALSE(model->has_tools);
    EXPECT_LT(model->asked.size(), 32768u);
    for (auto token : {"original task", "test failed", "draft plan"}) EXPECT_NE(model->asked.find(token), std::string::npos);
    for (auto token : {"system context", "private", "base64"}) EXPECT_EQ(model->asked.find(token), std::string::npos);
    model->bad = true;
    EXPECT_FALSE(turn.consult(history, "", "session", abort).success);
    model->bad = false;
    EXPECT_TRUE(turn.consult(history, "", "session", abort).success);
    EXPECT_FALSE(turn.consult(history, "", "session", abort).success);
    EXPECT_EQ(model->calls, 3);
    AdvisorTurn full(model, "Reviewer", true);
    EXPECT_TRUE(full.consult(history, "", "session", abort).success);
    EXPECT_NE(model->asked.find("system context"), std::string::npos);
    EXPECT_GT(model->asked.size(), 50000u);
    EXPECT_EQ(model->asked.find("private"), std::string::npos);
}

TEST(Advisor, TimeoutAndUserInterruptReleasePendingCall) {
    for (bool interrupt : {false, true}) {
        auto model = std::make_shared<Reviewer>();
        model->block = true;
        auto abort = std::make_shared<std::atomic<bool>>(false);
        auto future = std::async(std::launch::async, [model, abort, interrupt] {
            AdvisorTurn turn(model, "Reviewer", false, interrupt ? 3s : 100ms);
            return turn.consult({}, "plan", "test", *abort);
        });
        ASSERT_EQ(model->started.get_future().wait_for(2s), std::future_status::ready);
        if (interrupt) abort->store(true);
        ASSERT_EQ(future.wait_for(2s), std::future_status::ready);
        auto result = future.get();
        EXPECT_FALSE(result.success);
        EXPECT_NE(result.output.find(interrupt ? "Interrupted" : "timeout"), std::string::npos);
        EXPECT_TRUE(wait_for_abandoned_work(2s));
    }
}

TEST(Advisor, MainLoopOnlyOffersAndRunsToolWhenEnabled) {
    acecode_test::MemoryTestHome home{"advisor-loop"};
    SessionManager session;
    session.start_session(home.root().string(), "stub", "main");
    auto main = std::make_shared<acecode_test::StubLlmProvider>();
    auto model = std::make_shared<Reviewer>();
    ToolExecutor tools;
    tools.register_tool(create_advisor_tool());
    PermissionManager permissions;
    acecode_test::AgentLoopFixture fixture([main] { return main; }, tools, {}, home.root().string(), permissions);
    fixture.services.session = &session;
    fixture.services.advisor_provider = [model](const std::string&) { return model; };
    auto loop = fixture.make();
    loop->start();
    const auto run = [&] {
        auto done = std::make_shared<std::promise<void>>();
        auto completion = done->get_future();
        const auto subscription = loop->events().subscribe([done](const SessionEvent& e) {
            if (e.kind == SessionEventKind::Done) done->set_value();
        });
        EXPECT_TRUE(loop->submit("Check result"));
        EXPECT_EQ(completion.wait_for(15s), std::future_status::ready);
        loop->events().unsubscribe(subscription);
    };
    main->push_text("Without review");
    run();
    EXPECT_TRUE(main->tools_for_turn(0).empty());
    ASSERT_TRUE(session.set_advisor({"Second", false}));
    main->push_tool_call("advisor", "{}");
    main->push_text("Verified");
    run();
    ASSERT_EQ(main->tools_for_turn(1).size(), 1u);
    EXPECT_EQ(main->tools_for_turn(1).front().name, "advisor");
    EXPECT_EQ(model->calls, 1);
    const auto messages = main->messages_for_turn(2);
    EXPECT_TRUE(std::any_of(messages.begin(), messages.end(), [](const ChatMessage& m) {
        return m.role == "tool" && m.content.find("Check the failing test first") != std::string::npos;
    }));
    ASSERT_TRUE(session.set_advisor({}));
    main->push_tool_call("advisor", "{}");
    main->push_text("Disabled");
    run();
    EXPECT_TRUE(main->tools_for_turn(3).empty());
    EXPECT_EQ(model->calls, 1);
    loop->shutdown();
}
} // namespace
} // namespace acecode::agent

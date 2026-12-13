#include <gtest/gtest.h>

#include "session_host/advisor_command.hpp"
#include "session_host/session_registry.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "web/handlers/builtin_command_handler.hpp"

namespace acecode {
TEST(AdvisorCommand, SavedChoiceSurvivesResumeButNotNewSession) {
    acecode_test::MemoryTestHome home{"advisor"};
    SessionManager session;
    session.start_session(home.root().string(), "openai", "main");
    AppConfig config;
    config.saved_models = {{"My reviewer", "openai"}, {"External runtime", "codex"}};
    const auto run = [&](const std::string& args) {
        return run_advisor_command(session, config, "openai", args);
    };
    EXPECT_TRUE(session.current_advisor().model_name.empty());
    EXPECT_NE(run("").message.find("My reviewer"), std::string::npos);
    ASSERT_TRUE(run("My reviewer").ok);
    EXPECT_FALSE(session.current_advisor().full_text);
    ASSERT_TRUE(run("--full My reviewer").ok);
    EXPECT_FALSE(run("missing").ok);
    EXPECT_FALSE(run("External runtime").ok);
    EXPECT_FALSE(run_advisor_command(session, config, "codex", "My reviewer").ok);
    ChatMessage user;
    user.role = "user";
    user.content = "task";
    session.on_message(user);
    const auto id = session.current_session_id();
    session.resume_session(id);
    EXPECT_EQ(session.current_advisor().model_name, "My reviewer");
    EXPECT_TRUE(session.current_advisor().full_text);
    EXPECT_TRUE(run("off").ok);
    session.resume_session(id);
    EXPECT_TRUE(session.current_advisor().model_name.empty());
    EXPECT_TRUE(run("--compact My reviewer").ok);
    session.end_current_session();
    session.start_session(home.root().string(), "openai", "main");
    EXPECT_TRUE(session.current_advisor().model_name.empty());
}

TEST(AdvisorCommand, NewTaskCanReplayChangesWithoutStartingAModelTurn) {
    acecode_test::MemoryTestHome home{"advisor-notice"};
    ToolExecutor tools;
    PermissionManager permissions;
    AppConfig config;
    config.saved_models = {{"My reviewer", "openai", "http://127.0.0.1:9/v1", "test", "reviewer"}};
    SessionRegistryDeps deps;
    deps.provider_accessor = [] { return std::shared_ptr<LlmProvider>{}; };
    deps.tools = &tools;
    deps.cwd = home.root().string();
    deps.config = &config;
    deps.template_permissions = &permissions;
    SessionRegistry registry(std::move(deps));
    const auto id = registry.create({});
    auto entry = registry.acquire(id);
    ASSERT_TRUE(entry && entry->sm && entry->loop);
    const auto run = [&](const std::string& args) {
        return registry.execute_builtin_command(id, {"advisor", args, {}}).status;
    };

    EXPECT_EQ(run(""), BuiltinCommandStatus::Accepted);
    EXPECT_EQ(run("missing"), BuiltinCommandStatus::Failed);
    EXPECT_TRUE(entry->sm->load_active_messages().empty());
    ASSERT_EQ(run("My reviewer"), BuiltinCommandStatus::Accepted);
    auto messages = entry->sm->load_active_messages();
    ASSERT_EQ(messages.size(), 1u);
    EXPECT_EQ(messages[0].role, "system");
    EXPECT_EQ(messages[0].content, "开启顾问 My reviewer");
    EXPECT_EQ(messages[0].metadata["system_notice"]["code"], "advisor_compact");
    EXPECT_EQ(messages[0].metadata["system_notice"]["params"]["model"], "My reviewer");
    EXPECT_EQ(messages[0].metadata["transcript_only"], true);
    EXPECT_EQ(entry->sm->current_turn_count(), 0);
    EXPECT_TRUE(entry->loop->messages().empty());

    ASSERT_EQ(run("--full My reviewer"), BuiltinCommandStatus::Accepted);
    ASSERT_EQ(run("off"), BuiltinCommandStatus::Accepted);
    messages = entry->sm->load_active_messages();
    ASSERT_EQ(messages.size(), 3u);
    EXPECT_EQ(messages[1].content, "开启顾问 My reviewer");
    EXPECT_EQ(messages[1].metadata["system_notice"]["code"], "advisor_full");
    EXPECT_EQ(messages[2].metadata["system_notice"]["code"], "advisor_off");
    EXPECT_EQ(entry->sm->current_turn_count(), 0);
}

TEST(AdvisorCommand, WebAcceptsModelWithSpaces) {
    auto parsed = web::parse_builtin_command_request(R"({"command":"/advisor --full My reviewer"})");
    ASSERT_TRUE(parsed.ok);
    EXPECT_EQ(parsed.request.name, "advisor");
    EXPECT_EQ(parsed.request.args, "--full My reviewer");
}
} // namespace acecode

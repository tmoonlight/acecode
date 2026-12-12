#include <gtest/gtest.h>

#include "session_host/advisor_command.hpp"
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

TEST(AdvisorCommand, WebAcceptsModelWithSpaces) {
    auto parsed = web::parse_builtin_command_request(R"({"command":"/advisor --full My reviewer"})");
    ASSERT_TRUE(parsed.ok);
    EXPECT_EQ(parsed.request.name, "advisor");
    EXPECT_EQ(parsed.request.args, "--full My reviewer");
}
} // namespace acecode

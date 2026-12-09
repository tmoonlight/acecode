#include <gtest/gtest.h>

#include "web/handlers/builtin_command_handler.hpp"

TEST(BuiltinCommandHandler, ParsesSupportedCommandName) {
    auto parsed = acecode::web::parse_builtin_command_request(
        R"({"command":"init","display_text":"/init"})");

    ASSERT_TRUE(parsed.ok) << parsed.error;
    EXPECT_EQ(parsed.request.name, "init");
    EXPECT_EQ(parsed.request.args, "");
    EXPECT_EQ(parsed.request.display_text, "/init");
}

TEST(BuiltinCommandHandler, ParsesSlashTextAndArgs) {
    auto parsed = acecode::web::parse_builtin_command_request(
        R"({"command":"/compact now"})");

    ASSERT_TRUE(parsed.ok) << parsed.error;
    EXPECT_EQ(parsed.request.name, "compact");
    EXPECT_EQ(parsed.request.args, "now");
    EXPECT_EQ(parsed.request.display_text, "/compact now");
}

TEST(BuiltinCommandHandler, ParsesGoalCommand) {
    auto parsed = acecode::web::parse_builtin_command_request(
        R"({"command":"/goal --tokens 50K finish migration"})");

    ASSERT_TRUE(parsed.ok) << parsed.error;
    EXPECT_EQ(parsed.request.name, "goal");
    EXPECT_EQ(parsed.request.args, "--tokens 50K finish migration");
    EXPECT_EQ(parsed.request.display_text, "/goal --tokens 50K finish migration");
}

TEST(BuiltinCommandHandler, ParsesPlanCommand) {
    auto parsed = acecode::web::parse_builtin_command_request(
        R"({"command":"/plan inspect the updater flow"})");

    ASSERT_TRUE(parsed.ok) << parsed.error;
    EXPECT_EQ(parsed.request.name, "plan");
    EXPECT_EQ(parsed.request.args, "inspect the updater flow");
    EXPECT_EQ(parsed.request.display_text, "/plan inspect the updater flow");
}

TEST(BuiltinCommandHandler, ParsesSandboxCommand) {
    auto parsed = acecode::web::parse_builtin_command_request(
        R"({"command":"/sandbox off"})");
    ASSERT_TRUE(parsed.ok) << parsed.error;
    EXPECT_EQ(parsed.request.name, "sandbox");
    EXPECT_EQ(parsed.request.args, "off");
    EXPECT_EQ(parsed.request.display_text, "/sandbox off");
}

// 场景:网页输入 /memory list --scope=workspace。
// 期望:作为内置命令放行,名字与参数原样拆出(openspec unify-memory-system 6.3)。
TEST(BuiltinCommandHandler, ParsesMemoryCommand) {
    auto parsed = acecode::web::parse_builtin_command_request(
        R"({"command":"/memory list --scope=workspace"})");
    ASSERT_TRUE(parsed.ok) << parsed.error;
    EXPECT_EQ(parsed.request.name, "memory");
    EXPECT_EQ(parsed.request.args, "list --scope=workspace");
}

TEST(BuiltinCommandHandler, RejectsUnsupportedCommand) {
    auto parsed = acecode::web::parse_builtin_command_request(
        R"({"command":"model"})");

    EXPECT_FALSE(parsed.ok);
    EXPECT_EQ(parsed.status, 400);
    EXPECT_EQ(parsed.error, "unsupported command");
    EXPECT_EQ(parsed.request.name, "model");
    auto body = acecode::web::builtin_command_error_json(parsed);
    EXPECT_EQ(body["error"], "unsupported command");
    EXPECT_EQ(body["command"], "model");
}

TEST(BuiltinCommandHandler, RejectsBadJson) {
    auto parsed = acecode::web::parse_builtin_command_request("{");

    EXPECT_FALSE(parsed.ok);
    EXPECT_EQ(parsed.status, 400);
    EXPECT_NE(parsed.error.find("bad json"), std::string::npos);
}

// 场景:旧的远程控制命令 /rc、/remote-control 随旧协议删除。
// 期望:HTTP 命令网关不再放行,按未知命令拒绝(不会再落到任何宿主处理器)。
TEST(BuiltinCommandHandler, RejectsRemovedRemoteControlCommands) {
    for (const char* body : {R"({"command":"/rc"})",
                             R"({"command":"/rc off"})",
                             R"({"command":"/remote-control show"})"}) {
        auto parsed = acecode::web::parse_builtin_command_request(body);
        EXPECT_FALSE(parsed.ok) << body;
        EXPECT_EQ(parsed.error, "unsupported command") << body;
    }
    EXPECT_FALSE(acecode::web::is_supported_builtin_command("rc"));
    EXPECT_FALSE(acecode::web::is_supported_builtin_command("remote-control"));
}

// 设置 > 迁移(src/adapters/migration/)的单元测试。
// 每个用例用临时目录假装成 Claude Code / Codex / OpenCode 的数据目录,不碰本机真实数据。

#include <gtest/gtest.h>

#include "migration/config_items.hpp"
#include "migration/migration_scan.hpp"
#include "migration/migration_util.hpp"
#include "migration/mini_toml.hpp"
#include "migration/session_import.hpp"
#include "session/opencode_import.hpp"
#include "session/session_storage.hpp"
#include "utils/utf8_path.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace mig = acecode::migration;
using nlohmann::json;

namespace {

fs::path temp_dir(const std::string& hint) {
    auto dir = fs::temp_directory_path() /
        ("acecode_migration_" + hint + "_" + std::to_string(std::random_device{}()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void write_file(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << content;
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string jsonl(const std::vector<json>& lines) {
    std::string out;
    for (const auto& line : lines) out += line.dump() + "\n";
    return out;
}

mig::MigrationEnvironment make_env(const fs::path& root) {
    mig::MigrationEnvironment env;
    env.home = acecode::path_to_utf8(root);
    env.claude_home = acecode::path_to_utf8(root / ".claude");
    env.claude_json = acecode::path_to_utf8(root / ".claude.json");
    env.codex_home = acecode::path_to_utf8(root / ".codex");
    env.opencode_config_dir = acecode::path_to_utf8(root / ".config" / "opencode");
    env.opencode_data_dir = acecode::path_to_utf8(root / ".local" / "share" / "opencode");
    env.acecode_data_dir = acecode::path_to_utf8(root / "acecode-data");
    env.acecode_home = acecode::path_to_utf8(root / ".acecode");
    env.now_ms = 1797000000000LL;
    return env;
}

const mig::MigrationItem* find_item(const mig::MigrationScan& scan, const std::string& id) {
    for (const auto& item : scan.items) {
        if (item.id == id) return &item;
    }
    return nullptr;
}

std::size_t count_kind(const mig::MigrationScan& scan, const std::string& kind) {
    return static_cast<std::size_t>(std::count_if(scan.items.begin(), scan.items.end(),
        [&kind](const mig::MigrationItem& item) { return item.kind == kind; }));
}

} // namespace

TEST(MigrationToml, ParsesCodexConfigShapes) {
    // 场景:Codex 的 config.toml 里常见的写法都出现一次:顶层键、带引号的表名、
    // 嵌套 env 表、行内表、跨行数组、转义与多行字符串、注释。
    // 期望:解析成对应的 JSON 结构,读迁移需要的字段时不丢值。
    const std::string text =
        "model = \"gpt-5.5\" # 默认模型\n"
        "model_provider = \"relay\"\n"
        "approval_policy = 'on-request'\n"
        "[model_providers.relay]\n"
        "name = \"Relay\"\n"
        "base_url = \"https://relay.example.com/v1\"\n"
        "env_key = \"RELAY_KEY\"\n"
        "wire_api = \"responses\"\n"
        "[mcp_servers.\"my docs\"]\n"
        "command = \"npx\"\n"
        "args = [\n  \"-y\", # 注释\n  \"docs-mcp\",\n]\n"
        "env = { TOKEN = \"a\\tb\", NUM = \"1\" }\n"
        "[mcp_servers.remote]\n"
        "url = \"https://mcp.example.com/mcp?x=1\"\n"
        "startup_timeout_sec = 20\n"
        "[notice]\n"
        "text = \"\"\"\nline1\nline2\"\"\"\n"
        "ratio = 0.5\n"
        "[[profiles_list]]\n"
        "name = \"a\"\n"
        "[[profiles_list]]\n"
        "name = \"b\"\n";
    std::vector<std::string> warnings;
    const json doc = mig::parse_toml_document(text, &warnings);
    EXPECT_TRUE(warnings.empty()) << (warnings.empty() ? "" : warnings[0]);
    EXPECT_EQ(doc["model"], "gpt-5.5");
    EXPECT_EQ(doc["approval_policy"], "on-request");
    EXPECT_EQ(doc["model_providers"]["relay"]["wire_api"], "responses");
    EXPECT_EQ(doc["mcp_servers"]["my docs"]["args"], json::array({"-y", "docs-mcp"}));
    EXPECT_EQ(doc["mcp_servers"]["my docs"]["env"]["TOKEN"], "a\tb");
    EXPECT_EQ(doc["mcp_servers"]["remote"]["startup_timeout_sec"], 20);
    EXPECT_EQ(doc["notice"]["text"], "line1\nline2");
    EXPECT_DOUBLE_EQ(doc["notice"]["ratio"].get<double>(), 0.5);
    ASSERT_EQ(doc["profiles_list"].size(), 2u);
    EXPECT_EQ(doc["profiles_list"][1]["name"], "b");
}

TEST(MigrationToml, SkipsBrokenLinesWithoutLosingTheRest) {
    // 场景:配置里有一行写坏了(没有等号)、还有一个写坏的表头。
    // 期望:坏行记一条警告后跳过;坏表头下面的键不能落进上一个表;其它键照常读出。
    // 回归:整份解析失败会让 Codex 的 MCP 和模型全部迁不过来。
    const std::string text =
        "model = \"gpt\"\n"
        "this line is broken\n"
        "[ok]\n"
        "a = 1\n"
        "[bad\n"
        "b = 2\n"
        "[later]\n"
        "c = 3\n";
    std::vector<std::string> warnings;
    const json doc = mig::parse_toml_document(text, &warnings);
    EXPECT_EQ(warnings.size(), 2u);
    EXPECT_EQ(doc["model"], "gpt");
    EXPECT_EQ(doc["ok"]["a"], 1);
    EXPECT_FALSE(doc["ok"].contains("b"));
    EXPECT_EQ(doc["later"]["c"], 3);
}

TEST(MigrationClaudeSession, FollowsMainChainAndPairsTools) {
    // 场景:一份 Claude Code 会话记录,包含:请求日志行、带系统提醒的用户输入、
    // 分成两行流式写入的同一条助手消息(正文 + 工具调用)、工具结果、思考块、
    // 子代理侧链、一次回退留下的废弃分支、一次压缩边界、自定义标题。
    // 期望:只沿主线还原 user / assistant / tool;思考块、侧链、废弃分支都不出现;
    // 压缩前的历史经 logicalParentUuid 接上;标题取自定义标题。
    const fs::path dir = temp_dir("claude_chain");
    const fs::path file = dir / "s1.jsonl";
    write_file(file, jsonl({
        {{"type", "api-request-blob"}, {"payload", "huge"}},
        {{"parentUuid", nullptr}, {"uuid", "u1"}, {"type", "user"}, {"cwd", "C:/proj"},
         {"timestamp", "2026-12-01T00:00:00.000Z"},
         {"message", {{"role", "user"}, {"content", "修复登录<system-reminder>内部提醒</system-reminder>"}}}},
        {{"parentUuid", "u1"}, {"uuid", "a1"}, {"type", "assistant"},
         {"message", {{"id", "m1"}, {"role", "assistant"}, {"content", json::array({
             {{"type", "thinking"}, {"thinking", "secret"}},
             {{"type", "text"}, {"text", "先看代码"}}})}}}},
        {{"parentUuid", "a1"}, {"uuid", "a2"}, {"type", "assistant"},
         {"message", {{"id", "m1"}, {"role", "assistant"}, {"content", json::array({
             {{"type", "tool_use"}, {"id", "toolu_1"}, {"name", "Read"}, {"input", {{"file_path", "a.cpp"}}}}})}}}},
        {{"parentUuid", "a2"}, {"uuid", "side"}, {"type", "assistant"}, {"isSidechain", true},
         {"message", {{"id", "mx"}, {"role", "assistant"}, {"content", "子代理的话"}}}},
        {{"parentUuid", "a2"}, {"uuid", "u2"}, {"type", "user"},
         {"message", {{"role", "user"}, {"content", json::array({
             {{"type", "tool_result"}, {"tool_use_id", "toolu_1"}, {"content", "int main(){}"}}})}}}},
        // 废弃分支:用户回退后在 u2 下重新提问,旧的 u3 / a3 不该出现。
        {{"parentUuid", "u2"}, {"uuid", "u3"}, {"type", "user"},
         {"message", {{"role", "user"}, {"content", "旧问题"}}}},
        {{"parentUuid", "u3"}, {"uuid", "a3"}, {"type", "assistant"},
         {"message", {{"id", "m3"}, {"role", "assistant"}, {"content", "旧回答"}}}},
        {{"parentUuid", nullptr}, {"logicalParentUuid", "u2"}, {"uuid", "cb"}, {"type", "system"},
         {"subtype", "compact_boundary"}},
        {{"parentUuid", "cb"}, {"uuid", "cs"}, {"type", "user"}, {"isCompactSummary", true},
         {"message", {{"role", "user"}, {"content", "压缩摘要"}}}},
        {{"parentUuid", "cs"}, {"uuid", "u4"}, {"type", "user"},
         {"message", {{"role", "user"}, {"content", "<command-name>/review</command-name><command-args>main</command-args>"}}}},
        {{"parentUuid", "u4"}, {"uuid", "a4"}, {"type", "assistant"},
         {"message", {{"id", "m4"}, {"role", "assistant"}, {"content", json::array({{{"type", "text"}, {"text", "好的"}}})}}}},
        {{"type", "custom-title"}, {"customTitle", "登录修复"}},
    }));

    const auto converted = mig::convert_claude_session_file(acecode::path_to_utf8(file));
    ASSERT_EQ(converted.messages.size(), 5u);
    EXPECT_EQ(converted.messages[0].role, "user");
    EXPECT_EQ(converted.messages[0].content, "修复登录");
    EXPECT_EQ(converted.messages[1].role, "assistant");
    EXPECT_EQ(converted.messages[1].content, "先看代码");
    ASSERT_EQ(converted.messages[1].tool_calls.size(), 1u);
    EXPECT_EQ(converted.messages[1].tool_calls[0]["function"]["name"], "Read");
    EXPECT_EQ(converted.messages[2].role, "tool");
    EXPECT_EQ(converted.messages[2].tool_call_id, "toolu_1");
    EXPECT_EQ(converted.messages[2].content, "int main(){}");
    EXPECT_EQ(converted.messages[3].content, "/review main");
    EXPECT_EQ(converted.messages[4].content, "好的");
    EXPECT_EQ(converted.title, "登录修复");
    fs::remove_all(dir);
}

TEST(MigrationCodexSession, SkipsInjectedContextAndKeepsTools) {
    // 场景:一份 Codex rollout:Codex 注入的环境上下文与 AGENTS.md(user 角色)、
    // developer 消息、真实用户输入、助手正文、函数调用 + 数组形式的结果、
    // apply_patch 这类 custom 工具 + 旧版 JSON 包裹的结果、加密推理。
    // 期望:注入内容与推理都不出现;工具调用与结果一一对应;custom 工具的输入包成 {"input": ...}。
    const fs::path dir = temp_dir("codex_rollout");
    const fs::path file = dir / "rollout.jsonl";
    auto item = [](json payload) { return json{{"type", "response_item"}, {"timestamp", "2026-12-01T00:00:00Z"}, {"payload", payload}}; };
    write_file(file, jsonl({
        {{"type", "session_meta"}, {"payload", {{"id", "t1"}, {"cwd", "C:/proj"}}}},
        item({{"type", "message"}, {"role", "developer"}, {"content", json::array({{{"type", "input_text"}, {"text", "rules"}}})}}),
        item({{"type", "message"}, {"role", "user"}, {"content", json::array({
            {{"type", "input_text"}, {"text", "# AGENTS.md instructions for C:/proj\n\n<INSTRUCTIONS>x</INSTRUCTIONS>"}},
            {{"type", "input_text"}, {"text", "<environment_context>\n  <cwd>C:/proj</cwd>\n</environment_context>"}}})}}),
        item({{"type", "message"}, {"role", "user"}, {"content", json::array({
            {{"type", "input_text"}, {"text", "加一个测试"}},
            {{"type", "input_image"}, {"image_url", "data:image/png;base64,AAAA"}}})}}),
        item({{"type", "reasoning"}, {"encrypted_content", "zzz"}}),
        item({{"type", "message"}, {"role", "assistant"}, {"content", json::array({{{"type", "output_text"}, {"text", "我来跑一下"}}})}}),
        item({{"type", "function_call"}, {"name", "exec"}, {"arguments", "{\"cmd\":\"ls\"}"}, {"call_id", "call_1"}}),
        item({{"type", "function_call_output"}, {"call_id", "call_1"},
              {"output", json::array({{{"type", "input_text"}, {"text", "a.txt"}}})}}),
        item({{"type", "custom_tool_call"}, {"name", "apply_patch"}, {"input", "*** Begin Patch"}, {"call_id", "call_2"}}),
        item({{"type", "custom_tool_call_output"}, {"call_id", "call_2"},
              {"output", "{\"output\":\"Success\",\"metadata\":{}}"}}),
        item({{"type", "message"}, {"role", "assistant"}, {"content", json::array({{{"type", "output_text"}, {"text", "完成"}}})}}),
    }));
    const auto converted = mig::convert_codex_rollout_file(acecode::path_to_utf8(file));
    ASSERT_EQ(converted.messages.size(), 6u);
    EXPECT_EQ(converted.messages[0].role, "user");
    EXPECT_EQ(converted.messages[0].content, "加一个测试\n[图片]");
    EXPECT_EQ(converted.messages[1].role, "assistant");
    EXPECT_EQ(converted.messages[1].content, "我来跑一下");
    ASSERT_EQ(converted.messages[1].tool_calls.size(), 1u);
    EXPECT_EQ(converted.messages[2].content, "a.txt");
    ASSERT_EQ(converted.messages[3].tool_calls.size(), 1u);
    EXPECT_EQ(converted.messages[3].tool_calls[0]["function"]["arguments"], "{\"input\":\"*** Begin Patch\"}");
    EXPECT_EQ(converted.messages[4].role, "tool");
    EXPECT_EQ(converted.messages[4].content, "Success");
    EXPECT_EQ(converted.messages[5].content, "完成");
    fs::remove_all(dir);
}

TEST(MigrationSessions, RepairToolPairsAddsMissingAndDropsOrphans) {
    // 场景:被中断的会话里有一个没有结果的工具调用,另有一条找不到调用的工具结果。
    // 期望:缺结果的调用补一条占位结果;孤立的结果丢掉(发给模型会报错)。
    std::vector<acecode::ChatMessage> messages(4);
    messages[0].role = "user";
    messages[0].content = "hi";
    messages[1].role = "assistant";
    messages[1].tool_calls = json::array({{{"id", "c1"}, {"type", "function"}, {"function", {{"name", "x"}, {"arguments", "{}"}}}}});
    messages[2].role = "user";
    messages[2].content = "next";
    messages[3].role = "tool";
    messages[3].tool_call_id = "orphan";
    mig::repair_tool_pairs(messages);
    ASSERT_EQ(messages.size(), 4u);
    EXPECT_EQ(messages[2].role, "tool");
    EXPECT_EQ(messages[2].tool_call_id, "c1");
    EXPECT_EQ(messages[3].content, "next");
}

TEST(MigrationScan, ClaudeConfigItemsAndSessionStatuses) {
    // 场景:假的 Claude Code 目录:settings.json 配了中转地址和令牌、~/.claude.json 有
    // 一个命令行 MCP 和一个远程 MCP、全局 CLAUDE.md、一个自定义命令、一个技能、
    // 两份会话(一个工作目录存在、一个已经不存在)。ACECode 已有同名 MCP "docs"。
    // 期望:模型的地址补上 /v1、带密钥默认不勾;远程 MCP 的地址拆成主机 + 路径;
    // 同名 MCP 标成 exists;技能在兼容开关打开时只显示「已生效」;
    // 会话按工作目录在不在分 ready / unavailable,且最近的默认勾选。
    const fs::path root = temp_dir("claude_scan");
    const auto env = make_env(root);
    const fs::path project = root / "work" / "proj";
    fs::create_directories(project);
    write_file(root / ".claude" / "settings.json",
        json{{"env", {{"ANTHROPIC_BASE_URL", "https://relay.example.com"},
                      {"ANTHROPIC_AUTH_TOKEN", "sk-test"},
                      {"ANTHROPIC_MODEL", "claude-opus-5-5"}}}}.dump());
    write_file(root / ".claude.json", json{{"mcpServers", {
        {"local", {{"command", "npx"}, {"args", {"-y", "pkg"}}, {"env", {{"KEY", "v"}}}}},
        {"remote", {{"type", "http"}, {"url", "https://mcp.example.com/api/mcp"}}},
        {"docs", {{"command", "docs"}}}}}}.dump());
    write_file(root / ".claude" / "CLAUDE.md", "全局规则\n");
    write_file(root / ".claude" / "commands" / "fix.md", "---\ndescription: fix\n---\nFix $ARGUMENTS\n");
    write_file(root / ".claude" / "skills" / "calc" / "SKILL.md", "---\nname: calc\n---\n");
    const std::string cwd = acecode::path_to_utf8(project);
    write_file(root / ".claude" / "projects" / "p" / "live.jsonl", jsonl({
        {{"parentUuid", nullptr}, {"uuid", "u1"}, {"type", "user"}, {"cwd", cwd},
         {"timestamp", "2026-12-01T00:00:00.000Z"},
         {"message", {{"role", "user"}, {"content", "第一条"}}}}}));
    write_file(root / ".claude" / "projects" / "p" / "gone.jsonl", jsonl({
        {{"parentUuid", nullptr}, {"uuid", "u1"}, {"type", "user"}, {"cwd", acecode::path_to_utf8(root / "missing")},
         {"message", {{"role", "user"}, {"content", "旧会话"}}}}}));

    mig::MigrationTargetState target;
    target.mcp_server_names.insert("docs");
    auto scan_env = env;
    scan_env.now_ms = mig::file_mtime_ms(root / ".claude" / "projects" / "p" / "live.jsonl") + 1000;
    const auto scan = mig::scan_migration_source(mig::kSourceClaude, scan_env, target, true);
    ASSERT_TRUE(scan.detected);

    const auto* model = find_item(scan, "model:anthropic:relay.example.com:claude-opus-5-5");
    ASSERT_NE(model, nullptr);
    EXPECT_EQ(model->payload["base_url"], "https://relay.example.com/v1");
    EXPECT_TRUE(model->secret);
    EXPECT_FALSE(model->selected);

    const auto* remote = find_item(scan, "mcp:remote");
    ASSERT_NE(remote, nullptr);
    EXPECT_EQ(remote->payload["url"], "https://mcp.example.com");
    EXPECT_EQ(remote->payload["sse_endpoint"], "/api/mcp");
    EXPECT_TRUE(find_item(scan, "mcp:local")->selected);
    EXPECT_EQ(find_item(scan, "mcp:docs")->status, "exists");

    EXPECT_EQ(count_kind(scan, "instructions"), 1u);
    ASSERT_NE(find_item(scan, "command:fix"), nullptr);
    const auto skill_it = std::find_if(scan.items.begin(), scan.items.end(),
        [](const mig::MigrationItem& item) { return item.kind == "skill"; });
    ASSERT_NE(skill_it, scan.items.end());
    EXPECT_EQ(skill_it->status, "active");

    const auto* live = find_item(scan, "session:live");
    ASSERT_NE(live, nullptr);
    EXPECT_EQ(live->status, "ready");
    EXPECT_TRUE(live->selected);
    EXPECT_EQ(live->name, "第一条");
    EXPECT_EQ(find_item(scan, "session:gone")->status, "unavailable");
    fs::remove_all(root);
}

TEST(MigrationScan, CodexAndOpencodeModelsAndMcp) {
    // 场景:Codex 用自建中转(wire_api = responses、密钥写在 experimental_bearer_token),
    // 配了一个命令行 MCP 与一个停用的 MCP;~/.codex/skills 有一个技能、prompts 有一个提示词。
    // OpenCode 的 opencode.json 配了自定义提供方(密钥在 auth.json)、本地与远程 MCP。
    // 期望:Codex 模型走 Responses 协议;停用的 MCP 不列;Codex 技能要复制(不是「已生效」);
    // OpenCode 的模型从 auth.json 取密钥,本地 MCP 的命令数组拆成命令 + 参数。
    const fs::path root = temp_dir("codex_opencode_scan");
    const auto env = make_env(root);
    write_file(root / ".codex" / "config.toml",
        "model = \"gpt-6\"\nmodel_provider = \"relay\"\n"
        "[model_providers.relay]\nname = \"Relay\"\nbase_url = \"https://relay.example.com/v1\"\n"
        "experimental_bearer_token = \"tok\"\nwire_api = \"responses\"\n"
        "[mcp_servers.fs]\ncommand = \"node\"\nargs = [\"fs.js\"]\n"
        "[mcp_servers.off]\ncommand = \"x\"\nenabled = false\n");
    write_file(root / ".codex" / "skills" / "grill" / "SKILL.md", "---\nname: grill\n---\n");
    write_file(root / ".codex" / "skills" / ".system" / "x" / "SKILL.md", "---\nname: x\n---\n");
    write_file(root / ".codex" / "prompts" / "deploy.md", "Deploy $1\n");

    mig::MigrationTargetState target;
    const auto codex = mig::scan_migration_source(mig::kSourceCodex, env, target, true);
    const auto* model = find_item(codex, "model:openai:relay.example.com:gpt-6");
    ASSERT_NE(model, nullptr);
    EXPECT_EQ(model->payload["api_protocol"], "responses");
    EXPECT_EQ(model->payload["api_key"], "tok");
    EXPECT_NE(find_item(codex, "mcp:fs"), nullptr);
    EXPECT_EQ(find_item(codex, "mcp:off"), nullptr);
    const auto* skill = find_item(codex, "skill:grill");
    ASSERT_NE(skill, nullptr);
    EXPECT_EQ(skill->status, "ready");
    EXPECT_EQ(find_item(codex, "skill:x"), nullptr);
    ASSERT_NE(find_item(codex, "command:deploy"), nullptr);

    write_file(root / ".config" / "opencode" / "opencode.json", json{
        {"provider", {{"myrelay", {{"npm", "@ai-sdk/openai-compatible"}, {"name", "My Relay"},
                                   {"options", {{"baseURL", "https://api.relay.dev/v1"}}},
                                   {"models", {{"glm-5", json::object()}}}}}}},
        {"mcp", {{"local", {{"type", "local"}, {"command", {"bunx", "mcp-x", "--flag"}}}},
                 {"web", {{"type", "remote"}, {"url", "https://web.example.com/mcp"}}}}}}.dump());
    write_file(root / ".local" / "share" / "opencode" / "auth.json",
        json{{"myrelay", {{"type", "api"}, {"key", "oc-key"}}}}.dump());
    const auto opencode = mig::scan_migration_source(mig::kSourceOpencode, env, target, true);
    const auto* oc_model = find_item(opencode, "model:openai:api.relay.dev:glm-5");
    ASSERT_NE(oc_model, nullptr);
    EXPECT_EQ(oc_model->payload["api_key"], "oc-key");
    const auto* local = find_item(opencode, "mcp:local");
    ASSERT_NE(local, nullptr);
    EXPECT_EQ(local->payload["command"], "bunx");
    EXPECT_EQ(local->payload["args"], json::array({"mcp-x", "--flag"}));
    EXPECT_EQ(find_item(opencode, "mcp:web")->payload["sse_endpoint"], "/mcp");
    fs::remove_all(root);
}

TEST(MigrationApply, FileItemsAreIdempotent) {
    // 场景:迁全局指令、Claude 命令、Codex 技能各一次,然后再迁一次。
    // 期望:指令追加到 ~/.acecode/AGENTS.md 并带来源标记,第二次跳过不重复追加;
    // Claude 命令写进 <数据目录>/commands 并补上 arguments: claude;技能整个目录复制;
    // 目标已存在时跳过,不覆盖用户自己的文件。
    const fs::path root = temp_dir("apply_files");
    const auto env = make_env(root);
    write_file(root / ".acecode" / "AGENTS.md", "已有内容");
    write_file(root / ".claude" / "CLAUDE.md", "用中文回答\n");
    write_file(root / ".claude" / "commands" / "fix.md", "---\ndescription: fix\n---\nFix $0\n");
    write_file(root / ".codex" / "skills" / "grill" / "SKILL.md", "---\nname: grill\n---\n");
    write_file(root / ".codex" / "skills" / "grill" / "agents" / "a.yaml", "x: 1\n");

    const auto instructions = mig::make_instructions_item(mig::kSourceClaude, root / ".claude" / "CLAUDE.md", env);
    EXPECT_EQ(mig::apply_file_item(instructions, env).outcome, "migrated");
    const std::string agents = read_file(root / ".acecode" / "AGENTS.md");
    EXPECT_NE(agents.find("已有内容\n\n<!-- imported-from: claude ~/.claude/CLAUDE.md -->\n用中文回答\n"), std::string::npos);
    EXPECT_EQ(mig::apply_file_item(instructions, env).outcome, "skipped");
    EXPECT_EQ(mig::make_instructions_item(mig::kSourceClaude, root / ".claude" / "CLAUDE.md", env).status, "imported");

    const auto command = mig::make_command_item(mig::kSourceClaude, "fix", root / ".claude" / "commands" / "fix.md", true, env);
    EXPECT_EQ(mig::apply_file_item(command, env).outcome, "migrated");
    EXPECT_EQ(read_file(root / "acecode-data" / "commands" / "fix.md"),
              "---\narguments: claude\ndescription: fix\n---\nFix $0\n");
    EXPECT_EQ(mig::apply_file_item(command, env).outcome, "skipped");

    mig::MigrationScan scan;
    mig::add_skill_items(mig::kSourceCodex, root / ".codex" / "skills", false, env, {}, scan);
    ASSERT_EQ(scan.items.size(), 1u);
    EXPECT_EQ(mig::apply_file_item(scan.items[0], env).outcome, "migrated");
    EXPECT_TRUE(fs::exists(root / "acecode-data" / "skills" / "grill" / "agents" / "a.yaml"));
    fs::remove_all(root);
}

TEST(MigrationApply, SessionImportWritesSessionAndLedger) {
    // 场景:把一份 Claude Code 会话迁进一个项目目录,然后重新扫描。
    // 期望:项目目录里出现会话记录与元数据(标题、原始时间都带过来);
    // 迁移记录登记这一条,重新扫描时状态变成 imported,不会再迁第二份。
    const fs::path root = temp_dir("apply_session");
    const auto env = make_env(root);
    const fs::path project = root / "work" / "proj";
    fs::create_directories(project);
    const fs::path file = root / ".claude" / "projects" / "p" / "s1.jsonl";
    write_file(file, jsonl({
        {{"parentUuid", nullptr}, {"uuid", "u1"}, {"type", "user"}, {"cwd", acecode::path_to_utf8(project)},
         {"timestamp", "2026-12-01T08:00:00.000Z"},
         {"message", {{"role", "user"}, {"content", "你好"}}}},
        {{"parentUuid", "u1"}, {"uuid", "a1"}, {"type", "assistant"},
         {"message", {{"id", "m1"}, {"role", "assistant"}, {"content", "你好!"}}}},
        {{"type", "custom-title"}, {"customTitle", "打招呼"}},
    }));
    mig::MigrationScan scan;
    mig::scan_claude_sessions(env, scan);
    ASSERT_EQ(scan.items.size(), 1u);
    EXPECT_EQ(scan.items[0].name, "打招呼");

    const std::string project_dir = acecode::path_to_utf8(root / "acecode-data" / "projects" / "abc");
    const auto outcome = mig::import_session_item(scan.items[0], {acecode::path_to_utf8(project), project_dir}, env);
    ASSERT_EQ(outcome.outcome, "migrated") << outcome.reason;
    const auto meta = acecode::SessionStorage::read_meta(acecode::SessionStorage::meta_path(project_dir, outcome.session_id));
    EXPECT_EQ(meta.title, "打招呼");
    EXPECT_EQ(meta.created_at.rfind("2026-12-01T08:00:00", 0), 0u);
    EXPECT_EQ(meta.message_count, 2);
    const auto messages = acecode::SessionStorage::load_messages(
        acecode::SessionStorage::session_path(project_dir, outcome.session_id));
    ASSERT_EQ(messages.size(), 2u);
    EXPECT_EQ(messages[1].content, "你好!");

    mig::MigrationScan again;
    mig::scan_claude_sessions(env, again);
    ASSERT_EQ(again.items.size(), 1u);
    EXPECT_EQ(again.items[0].status, "imported");
    fs::remove_all(root);
}

TEST(MigrationSessions, RecentWindowAndPerProjectCap) {
    // 场景:同一项目 3 个最近会话 + 1 个 40 天前的会话,另一项目 1 个最近会话,每项目上限 2。
    // 期望:每个项目最多默认勾 2 条最近的;超过天数的不勾;不是 ready 的不勾但仍算「最近」。
    mig::MigrationScan scan;
    const std::int64_t now = 1797000000000LL;
    auto add = [&scan](const std::string& id, const std::string& cwd, std::int64_t updated, const std::string& status) {
        mig::MigrationItem item;
        item.kind = "session";
        item.id = id;
        item.cwd = cwd;
        item.updated_ms = updated;
        item.status = status;
        scan.items.push_back(item);
    };
    add("a1", "/p/a", now - 1000, "ready");
    add("a2", "/p/a", now - 2000, "imported");
    add("a3", "/p/a", now - 3000, "ready");
    add("a4", "/p/a", now - 40LL * 86400000LL, "ready");
    add("b1", "/p/b", now - 5000, "ready");
    mig::ScanOptions options;
    options.per_project = 2;
    mig::mark_recent_sessions(scan, options, now);
    EXPECT_TRUE(scan.items[0].selected);
    EXPECT_TRUE(scan.items[1].recent);
    EXPECT_FALSE(scan.items[1].selected);
    EXPECT_FALSE(scan.items[2].selected);
    EXPECT_FALSE(scan.items[3].recent);
    EXPECT_TRUE(scan.items[4].selected);
}

namespace {

void exec_sql(sqlite3* db, const std::string& sql) {
    char* raw = nullptr;
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &raw);
    const std::string error = raw ? raw : "";
    sqlite3_free(raw);
    ASSERT_EQ(rc, SQLITE_OK) << error;
}

} // namespace

TEST(MigrationOpencode, ReadsV2TablesAndSkipsChildSessions) {
    // 场景:OpenCode 2.x 的数据库(session_v2 / session_message / session_part),
    // 一个主会话(用户提问、助手正文 + 推理 + 一个已完成的工具调用)和一个子代理会话;
    // 同时残留着 1.x 的旧表。
    // 期望:有新表时只读新表;子代理会话不列;工具调用与结果配对,结果取 content 里的文字。
    // 回归:旧实现只认 1.x 的表,OpenCode 升级后新会话全部迁不过来。
    const fs::path dir = temp_dir("opencode_v2");
    const std::string db_path = acecode::path_to_utf8(dir / "opencode.db");
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(db_path.c_str(), &db), SQLITE_OK);
    exec_sql(db,
        "CREATE TABLE project (id TEXT PRIMARY KEY, worktree TEXT);"
        "CREATE TABLE session (id TEXT PRIMARY KEY, project_id TEXT, directory TEXT, title TEXT,"
        " time_created INTEGER, time_updated INTEGER, model TEXT);"
        "CREATE TABLE message (id TEXT, session_id TEXT, time_created INTEGER, time_updated INTEGER, data TEXT);"
        "CREATE TABLE part (id TEXT, message_id TEXT, session_id TEXT, time_created INTEGER, time_updated INTEGER, data TEXT);"
        "CREATE TABLE session_v2 (id TEXT PRIMARY KEY, project_id TEXT, parent_id TEXT, directory TEXT,"
        " title TEXT, model TEXT, time_created INTEGER, time_updated INTEGER, time_archived INTEGER);"
        "CREATE TABLE session_message (id TEXT PRIMARY KEY, session_id TEXT, type TEXT, seq INTEGER,"
        " time_created INTEGER, time_updated INTEGER, data TEXT);"
        "CREATE TABLE session_part (message_id TEXT, session_id TEXT, ordinal INTEGER, type TEXT,"
        " call_id TEXT, time_created INTEGER, time_updated INTEGER, data TEXT);"
        "INSERT INTO session VALUES ('old','p','C:/proj','旧表',1,1,'');"
        "INSERT INTO session_v2 VALUES ('ses_1','p',NULL,'C:/proj','新会话','{\"id\":\"glm-5\",\"providerID\":\"zai\"}',100,200,NULL);"
        "INSERT INTO session_v2 VALUES ('ses_child','p','ses_1','C:/proj','子代理',NULL,100,300,NULL);"
        "INSERT INTO session_message VALUES ('msg_1','ses_1','user',1,100,100,'{\"text\":\"列一下文件\"}');"
        "INSERT INTO session_message VALUES ('msg_2','ses_1','assistant',2,110,110,'{}');"
        "INSERT INTO session_message VALUES ('msg_c','ses_child','user',1,100,100,'{\"text\":\"x\"}');"
        "INSERT INTO session_part VALUES ('msg_2','ses_1',0,'reasoning',NULL,110,110,'{\"type\":\"reasoning\",\"text\":\"想一想\"}');"
        "INSERT INTO session_part VALUES ('msg_2','ses_1',1,'text',NULL,110,110,'{\"type\":\"text\",\"text\":\"好的\"}');"
        "INSERT INTO session_part VALUES ('msg_2','ses_1',2,'tool','call_1',110,110,"
        "'{\"type\":\"tool\",\"id\":\"call_1\",\"name\":\"bash\",\"state\":{\"status\":\"completed\","
        "\"input\":{\"command\":\"ls\"},\"content\":[{\"type\":\"text\",\"text\":\"a.txt\"}]}}');");
    sqlite3_close(db);

    std::string error;
    const auto sessions = acecode::list_all_opencode_sessions(db_path, &error);
    EXPECT_TRUE(error.empty()) << error;
    ASSERT_EQ(sessions.size(), 1u);
    EXPECT_EQ(sessions[0].opencode_session_id, "ses_1");
    EXPECT_EQ(sessions[0].model, "glm-5");

    const auto messages = acecode::convert_opencode_session_messages_for_test(db_path, sessions[0]);
    ASSERT_EQ(messages.size(), 3u);
    EXPECT_EQ(messages[0].content, "列一下文件");
    EXPECT_EQ(messages[1].content, "好的");
    EXPECT_EQ(messages[1].reasoning_content, "想一想");
    ASSERT_EQ(messages[1].tool_calls.size(), 1u);
    EXPECT_EQ(messages[2].role, "tool");
    EXPECT_EQ(messages[2].content, "a.txt");

    // 经迁移导入时沿用原会话时间(侧栏导入仍用导入时间,见 opencode_import_test)。
    mig::MigrationEnvironment env = make_env(dir);
    mig::MigrationItem item;
    item.id = "session:ses_1";
    item.kind = "session";
    item.name = "新会话";
    item.payload = {{"database", db_path}, {"session_id", "ses_1"}};
    const std::string project_dir = acecode::path_to_utf8(dir / "projects" / "p");
    const auto outcome = mig::import_session_item(item, {"C:/proj", project_dir}, env);
    ASSERT_EQ(outcome.outcome, "migrated") << outcome.reason;
    const auto meta = acecode::SessionStorage::read_meta(
        acecode::SessionStorage::meta_path(project_dir, outcome.session_id));
    EXPECT_EQ(meta.created_at.rfind("1970-01-01T00:00:00", 0), 0u);
    fs::remove_all(dir);
}

TEST(MigrationCodexSession, FallsBackToThreadHistoryWhenRolloutIsCompressed) {
    // 场景:新版 Codex 把旧的 rollout 压成 .jsonl.zst(状态库里的路径指向的文件已经不在),
    // 线程条目在 thread_history_1.sqlite 的 thread_items 里:用户输入、助手正文、
    // 输出为 null 且退出码非 0 的命令、MCP 调用、文件修改、推理。
    // 期望:扫描时这个线程仍可迁移(带上 history_db);导入后工具调用与结果成对,
    // null 字段不让整条会话失败,推理不出现。
    // 回归:只读 rollout 时本机 2144 个 Codex 会话(30 天内也有 131 个)全被标成「记录文件不存在」。
    const fs::path root = temp_dir("codex_history");
    auto env = make_env(root);
    const fs::path codex = root / ".codex";
    const fs::path project = root / "work";
    fs::create_directories(project);
    fs::create_directories(codex);
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(acecode::path_to_utf8(codex / "state_5.sqlite").c_str(), &db), SQLITE_OK);
    exec_sql(db,
        "CREATE TABLE threads (id TEXT PRIMARY KEY, rollout_path TEXT, created_at_ms INTEGER, updated_at_ms INTEGER,"
        " source TEXT, cwd TEXT, title TEXT, name TEXT, first_user_message TEXT, archived INTEGER);"
        "INSERT INTO threads VALUES ('t1','" + acecode::path_to_utf8(codex / "sessions" / "gone.jsonl") + "',"
        " 1797000000000, 1797000100000, 'vscode','" + acecode::path_to_utf8(project) + "','修复构建',NULL,'', 0);"
        "INSERT INTO threads VALUES ('t2','" + acecode::path_to_utf8(codex / "sessions" / "none.jsonl") + "',"
        " 1797000000000, 1797000100000, 'vscode','" + acecode::path_to_utf8(project) + "','没有内容',NULL,'', 0);"
        "INSERT INTO threads VALUES ('g1','x', 1, 2, '{\"subagent\":{\"other\":\"guardian\"}}','" +
        acecode::path_to_utf8(project) + "','审核',NULL,'', 0);");
    sqlite3_close(db);
    ASSERT_EQ(sqlite3_open(acecode::path_to_utf8(codex / "thread_history_1.sqlite").c_str(), &db), SQLITE_OK);
    exec_sql(db,
        "CREATE TABLE thread_items (thread_id TEXT, turn_id TEXT, item_id TEXT, rollout_ordinal INTEGER,"
        " created_at_ms INTEGER, item_json TEXT, item_type TEXT);"
        "INSERT INTO thread_items VALUES ('t1','u','1',1,0,'{\"type\":\"userMessage\",\"id\":\"1\",\"content\":[{\"type\":\"text\",\"text\":\"跑一下构建\"}]}','userMessage');"
        "INSERT INTO thread_items VALUES ('t1','u','2',2,0,'{\"type\":\"reasoning\",\"id\":\"2\",\"summary\":[]}','reasoning');"
        "INSERT INTO thread_items VALUES ('t1','u','3',3,0,'{\"type\":\"agentMessage\",\"id\":\"3\",\"text\":\"好\",\"phase\":null}','agentMessage');"
        "INSERT INTO thread_items VALUES ('t1','u','4',4,0,'{\"type\":\"commandExecution\",\"id\":\"exec-1\",\"command\":\"make\",\"cwd\":\"C:/w\",\"aggregatedOutput\":null,\"exitCode\":2,\"pluginId\":null}','commandExecution');"
        "INSERT INTO thread_items VALUES ('t1','u','5',5,0,'{\"type\":\"mcpToolCall\",\"id\":\"exec-2\",\"server\":\"docs\",\"tool\":\"search\",\"arguments\":{\"q\":\"x\"},\"result\":{\"content\":[{\"type\":\"text\",\"text\":\"hit\"}]},\"error\":null}','mcpToolCall');"
        "INSERT INTO thread_items VALUES ('t1','u','6',6,0,'{\"type\":\"fileChange\",\"id\":\"exec-3\",\"changes\":[{\"path\":\"a.txt\",\"kind\":{\"type\":\"add\"},\"diff\":\"hello\"}],\"status\":\"completed\"}','fileChange');"
        "INSERT INTO thread_items VALUES ('t1','u','7',7,0,'{\"type\":\"agentMessage\",\"id\":\"7\",\"text\":\"完成\"}','agentMessage');");
    sqlite3_close(db);

    mig::MigrationScan scan;
    mig::scan_codex_sessions(env, scan);
    ASSERT_EQ(scan.items.size(), 2u);  // 审核线程不列
    const auto* t1 = find_item(scan, "session:t1");
    ASSERT_NE(t1, nullptr);
    EXPECT_EQ(t1->status, "ready");
    EXPECT_TRUE(t1->payload.contains("history_db"));
    EXPECT_EQ(find_item(scan, "session:t2")->reason, "source_missing");

    const std::string project_dir = acecode::path_to_utf8(root / "acecode-data" / "projects" / "p");
    const auto outcome = mig::import_session_item(*t1, {acecode::path_to_utf8(project), project_dir}, env);
    ASSERT_EQ(outcome.outcome, "migrated") << outcome.reason;
    const auto messages = acecode::SessionStorage::load_messages(
        acecode::SessionStorage::session_path(project_dir, outcome.session_id));
    ASSERT_EQ(messages.size(), 6u);
    EXPECT_EQ(messages[0].content, "跑一下构建");
    EXPECT_EQ(messages[1].content, "好");
    ASSERT_EQ(messages[1].tool_calls.size(), 3u);
    EXPECT_EQ(messages[1].tool_calls[0]["function"]["name"], "shell");
    EXPECT_EQ(messages[1].tool_calls[1]["function"]["name"], "mcp__docs__search");
    EXPECT_EQ(messages[2].content, "\n(exit code 2)");
    EXPECT_EQ(messages[3].content, "hit");
    EXPECT_EQ(messages[4].content, "completed");
    EXPECT_EQ(messages[5].content, "完成");
    fs::remove_all(root);
}

TEST(MigrationSessions, PlacesScratchFoldersAndWorktrees) {
    // 场景:各种会话工作目录:系统临时目录、AppData 下 Claude 桌面版的 scratch-workspaces、
    // Codex 桌面版按日期建的对话目录、Documents/Codex 下的普通文件夹、仓库里的 worktree、空目录。
    // 期望:前三种与空目录放进「无工作区」;worktree 归到主仓库;其它按原文件夹当项目。
    // 回归:本机按默认勾选迁移时为这些草稿目录自动登记了 72 个项目,侧栏被淹没。
    const fs::path root = temp_dir("placement");
    auto env = make_env(root);
    env.temp_dir = acecode::path_to_utf8(root / "tmp");
    auto place = [&env](const fs::path& p) { return mig::place_session_folder(acecode::path_to_utf8(p), env); };
    EXPECT_TRUE(place(root / "tmp" / "scratch" / "gen").no_workspace);
    EXPECT_TRUE(place(root / "AppData" / "Local" / "Claude-Data" / "x" / "scratch-workspaces" / "s1").no_workspace);
    EXPECT_TRUE(place(root / "Documents" / "Codex" / "2026-12-15" / "new-chat").no_workspace);
    EXPECT_TRUE(mig::place_session_folder("", env).no_workspace);
    // 设了 CODEX_HOME、用户主目录又不同时,按 Codex 数据目录的上一级认出 Documents/Codex。
    auto other_home = env;
    other_home.home = acecode::path_to_utf8(root / "elsewhere");
    EXPECT_TRUE(mig::place_session_folder(
        acecode::path_to_utf8(root / "Documents" / "Codex" / "2026-12-01" / "chat"), other_home).no_workspace);
    const auto notes = place(root / "Documents" / "Codex" / "notes");
    EXPECT_FALSE(notes.no_workspace);
    EXPECT_EQ(mig::path_compare_key(notes.root), mig::path_compare_key(acecode::path_to_utf8(root / "Documents" / "Codex" / "notes")));
    const auto worktree = place(root / "repo" / ".claude" / "worktrees" / "brave-x");
    EXPECT_FALSE(worktree.no_workspace);
    EXPECT_EQ(mig::path_compare_key(worktree.root), mig::path_compare_key(acecode::path_to_utf8(root / "repo")));
    fs::remove_all(root);
}

TEST(MigrationApply, ScratchSessionGoesToNoWorkspace) {
    // 场景:一份 Claude Code 会话的工作目录在系统临时目录里,而且已经被删掉。
    // 期望:扫描时仍可迁移(placement = no_workspace,不因文件夹不在而标成不可迁);
    // 导入后会话放进按 id 生成的独立目录,元数据 no_workspace = true、cwd 就是那个目录。
    const fs::path root = temp_dir("scratch_session");
    auto env = make_env(root);
    env.temp_dir = acecode::path_to_utf8(root / "tmp");
    write_file(root / ".claude" / "projects" / "p" / "s9.jsonl", jsonl({
        {{"parentUuid", nullptr}, {"uuid", "u1"}, {"type", "user"},
         {"cwd", acecode::path_to_utf8(root / "tmp" / "gone")},
         {"message", {{"role", "user"}, {"content", "草稿里的问题"}}}},
        {{"parentUuid", "u1"}, {"uuid", "a1"}, {"type", "assistant"},
         {"message", {{"id", "m1"}, {"role", "assistant"}, {"content", "回答"}}}},
    }));
    const auto scan = mig::scan_migration_source(mig::kSourceClaude, env, {}, true);
    const auto* item = find_item(scan, "session:s9");
    ASSERT_NE(item, nullptr);
    EXPECT_EQ(item->status, "ready");
    EXPECT_EQ(item->placement, "no_workspace");

    const fs::path cache = root / "acecode-data" / "cache" / "no-workspace";
    mig::SessionImportTarget target;
    target.no_workspace_cwd = [&cache](const std::string& id) { return acecode::path_to_utf8(cache / id); };
    const auto outcome = mig::import_session_item(*item, target, env);
    ASSERT_EQ(outcome.outcome, "migrated") << outcome.reason;
    const std::string cwd = acecode::path_to_utf8(cache / outcome.session_id);
    EXPECT_TRUE(fs::is_directory(cache / outcome.session_id));
    const auto meta = acecode::SessionStorage::read_meta(acecode::SessionStorage::meta_path(
        acecode::SessionStorage::get_project_dir(cwd), outcome.session_id));
    EXPECT_TRUE(meta.no_workspace);
    EXPECT_EQ(meta.cwd, cwd);
    // 无工作区会话的记录目录按 cwd 算在数据目录下(与其它会话测试一样用完即删)。
    fs::remove_all(acecode::SessionStorage::get_project_dir(cwd));
    fs::remove_all(root);
}

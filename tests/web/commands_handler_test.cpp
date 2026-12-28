// 覆盖 src/web/handlers/commands_handler.cpp::build_commands_payload。
//
// 该函数是 GET /api/commands 的纯逻辑层。回归点:
//   - builtins 顺序意外被改(前端依赖 init→compact→feedback→goal→plan 展示)
//   - 缺 workspace_cwd 时返回了 skills 字段(应该不返回,向后兼容旧客户端)
//   - 传 workspace_cwd 时漏扫了 .agent/skills 项目目录
//   - skills 没按字典序 → 用户看到的下拉条目跳来跳去
//   - cfg.skills.disabled 中的 skill 漏到响应里
//   - workspace local 与 global 同名 skill 时未走 first-wins(workspace 优先)

#include <gtest/gtest.h>

#include "web/handlers/commands_handler.hpp"

#include "config/config.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_store.hpp"
#include "skills/skill_registry.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/encoding.hpp"

#include <filesystem>
#include <fstream>
#include <optional>
#include <random>
#include <string_view>

namespace fs = std::filesystem;

namespace {

void write_skill_md(const fs::path& root, const std::string& name,
                     const std::string& description) {
    fs::path dir = root / "general" / name;
    fs::create_directories(dir);
    std::ofstream ofs(dir / "SKILL.md", std::ios::binary);
    ofs << "---\n"
        << "name: " << name << "\n"
        << "description: " << description << "\n"
        << "---\n\n# " << name << "\n";
}

void write_command_md(const fs::path& root, const std::string& name,
                      const std::string& description,
                      const std::string& body) {
    fs::path path = root / ".opencode" / "commands" / (name + ".md");
    fs::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary);
    ofs << "---\n"
        << "description: " << description << "\n"
        << "---\n"
        << body << "\n";
}

void append_utf16le(std::string& out, char16_t ch) {
    out.push_back(static_cast<char>(ch & 0xFF));
    out.push_back(static_cast<char>((ch >> 8) & 0xFF));
}

std::string utf16le_bom_bytes(std::u16string_view text) {
    std::string out;
    out.push_back(static_cast<char>(0xFF));
    out.push_back(static_cast<char>(0xFE));
    for (char16_t ch : text) append_utf16le(out, ch);
    return out;
}

class CommandsHandlerTest : public ::testing::Test {
protected:
    fs::path tmp_root;

    void SetUp() override {
        std::random_device rd;
        std::mt19937_64 gen(rd());
        tmp_root = fs::temp_directory_path() /
                   ("acecode_commands_handler_test_" + std::to_string(gen()));
        fs::create_directories(tmp_root);
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(tmp_root, ec);
    }
};

} // namespace

// 场景:不传 workspace_cwd 时**完全不输出** `skills` 字段(向后兼容)。
// builtins 仍然在,顺序固定 init→compact→feedback→goal→plan。
TEST_F(CommandsHandlerTest, NoWorkspaceCwdOmitsSkillsField) {
    acecode::SkillRegistry registry;
    registry.set_scan_roots({tmp_root});
    registry.scan();

    auto payload = acecode::web::build_commands_payload(registry);

    ASSERT_TRUE(payload.contains("builtins"));
    EXPECT_FALSE(payload.contains("skills")) << "缺 workspace_cwd 不应输出 skills 字段";
    EXPECT_FALSE(payload.contains("commands")) << "缺 workspace_cwd 不应输出 commands 字段";

    ASSERT_EQ(payload["builtins"].size(), 10u);
    EXPECT_EQ(payload["builtins"][0]["name"].get<std::string>(), "init");
    EXPECT_EQ(payload["builtins"][1]["name"].get<std::string>(), "compact");
    EXPECT_EQ(payload["builtins"][2]["name"].get<std::string>(), "feedback");
    EXPECT_EQ(payload["builtins"][3]["name"].get<std::string>(), "goal");
    EXPECT_EQ(payload["builtins"][4]["name"].get<std::string>(), "plan");
    EXPECT_EQ(payload["builtins"][5]["name"].get<std::string>(), "lsp");
    EXPECT_EQ(payload["builtins"][6]["name"].get<std::string>(), "sandbox");
    // /memory 与 TUI 同一份文本实现,网页斜杠下拉也要列出(openspec unify-memory-system 6.3)。
    EXPECT_EQ(payload["builtins"][7]["name"].get<std::string>(), "memory");
    // /swarm 切换会话级蜂群模式(openspec add-mesh-swarm-mode),三端同一份实现。
    EXPECT_EQ(payload["builtins"][8]["name"].get<std::string>(), "swarm");
    EXPECT_EQ(payload["builtins"][9]["name"].get<std::string>(), "advisor");
    // 旧的 /rc(/remote-control)已随旧远程控制协议删除,不再出现在下拉里。
    for (const auto& builtin : payload["builtins"]) {
        EXPECT_NE(builtin["name"].get<std::string>(), "remote-control");
        EXPECT_FALSE(builtin.contains("aliases"));
    }
    for (const auto& builtin : payload["builtins"]) {
        EXPECT_FALSE(builtin["description"].get<std::string>().empty());
    }
}

TEST_F(CommandsHandlerTest, WorkspaceCwdIncludesOpencodeCommandsField) {
    write_command_md(tmp_root, "opsx-apply", "Apply OpenSpec change", "Apply $ARGUMENTS");

    acecode::SkillRegistry global;
    acecode::AppConfig cfg;
    auto payload = acecode::web::build_commands_payload(
        global, std::optional<std::string>{tmp_root.string()}, &cfg);

    ASSERT_TRUE(payload.contains("commands"));
    ASSERT_TRUE(payload["commands"].is_array());
    bool found = false;
    for (const auto& c : payload["commands"]) {
        if (c["name"].get<std::string>() == "opsx-apply") {
            found = true;
            EXPECT_EQ(c["description"].get<std::string>(), "Apply OpenSpec change");
            EXPECT_FALSE(c["subtask"].get<bool>());
        }
    }
    EXPECT_TRUE(found);
}

// 测试 helper:在 payload.skills 中按 name 找,返回 description(找不到 → nullopt)
static std::optional<std::string> find_skill_desc(const nlohmann::json& payload,
                                                   const std::string& name) {
    if (!payload.contains("skills")) return std::nullopt;
    for (const auto& s : payload["skills"]) {
        if (s["name"].get<std::string>() == name) {
            EXPECT_TRUE(s.contains("path"));
            EXPECT_TRUE(s.contains("mention"));
            EXPECT_NE(s.value("mention", "").find(s.value("path", "")), std::string::npos);
            return s["description"].get<std::string>();
        }
    }
    return std::nullopt;
}

// 场景:传 workspace_cwd + cfg 时,无论是否有 workspace skill,响应中都包含 skills 字段。
// 注意:不假设 skills 数组为空 — 全局 ~/.acecode/skills 可能已有 skills(开发机环境)。
TEST_F(CommandsHandlerTest, WorkspaceCwdYieldsSkillsField) {
    acecode::SkillRegistry global;
    acecode::AppConfig cfg;

    auto payload = acecode::web::build_commands_payload(
        global, std::optional<std::string>{tmp_root.string()}, &cfg);

    ASSERT_TRUE(payload.contains("skills"));
    ASSERT_TRUE(payload["skills"].is_array());
}

// 场景:workspace 内的 skill 出现在响应,且按 name 字典序排列(在我们三个 skill 之间检查相对顺序)。
// 不假设响应里只有这三个,因为全局根可能也有其他 skills。
TEST_F(CommandsHandlerTest, WorkspaceSkillsAppearInSortedOrder) {
    write_skill_md(tmp_root / ".agent" / "skills", "expander-zebra", "z desc");
    write_skill_md(tmp_root / ".agent" / "skills", "expander-alpha", "a desc");
    write_skill_md(tmp_root / ".agent" / "skills", "expander-mango", "m desc");

    acecode::SkillRegistry global;
    acecode::AppConfig cfg;
    auto payload = acecode::web::build_commands_payload(
        global, std::optional<std::string>{tmp_root.string()}, &cfg);

    ASSERT_TRUE(payload.contains("skills"));
    int idx_alpha = -1, idx_mango = -1, idx_zebra = -1;
    for (size_t i = 0; i < payload["skills"].size(); ++i) {
        const std::string n = payload["skills"][i]["name"].get<std::string>();
        if (n == "expander-alpha") idx_alpha = static_cast<int>(i);
        if (n == "expander-mango") idx_mango = static_cast<int>(i);
        if (n == "expander-zebra") idx_zebra = static_cast<int>(i);
    }
    EXPECT_GE(idx_alpha, 0);
    EXPECT_GE(idx_mango, 0);
    EXPECT_GE(idx_zebra, 0);
    EXPECT_LT(idx_alpha, idx_mango);
    EXPECT_LT(idx_mango, idx_zebra);
    EXPECT_EQ(find_skill_desc(payload, "expander-alpha").value_or(""), "a desc");
}

// 场景:cfg.skills.disabled 中的 skill 不出现在响应中。
TEST_F(CommandsHandlerTest, DisabledSkillsAreFiltered) {
    write_skill_md(tmp_root / ".agent" / "skills", "expander-kept", "keep me");
    write_skill_md(tmp_root / ".agent" / "skills", "expander-dropped", "drop me");

    acecode::SkillRegistry global;
    acecode::AppConfig cfg;
    cfg.skills.disabled = {"expander-dropped"};

    auto payload = acecode::web::build_commands_payload(
        global, std::optional<std::string>{tmp_root.string()}, &cfg);

    ASSERT_TRUE(payload.contains("skills"));
    EXPECT_TRUE(find_skill_desc(payload, "expander-kept").has_value());
    EXPECT_FALSE(find_skill_desc(payload, "expander-dropped").has_value())
        << "disabled skill 不应出现在响应里";
}

// 场景:builtins 描述非空,且与各入口的用户可见描述匹配。
// 防止有人改了 init_command.cpp / builtin_commands.cpp 的描述忘了同步这里。
TEST_F(CommandsHandlerTest, BuiltinDescriptionsMatchTuiRegistration) {
    acecode::SkillRegistry registry;
    registry.scan();

    auto payload = acecode::web::build_commands_payload(registry);

    EXPECT_EQ(payload["builtins"][0]["description"].get<std::string>(),
              "Analyze this codebase and generate (or improve) AGENTS.md");
    EXPECT_EQ(payload["builtins"][1]["description"].get<std::string>(),
              "Compress conversation history");
    EXPECT_EQ(payload["builtins"][2]["description"].get<std::string>(),
              "Send feedback with current-session desktop and daemon diagnostics");
    EXPECT_EQ(payload["builtins"][3]["description"].get<std::string>(),
              "Create, view, pause, resume, edit, or clear the thread goal");
    EXPECT_EQ(payload["builtins"][4]["description"].get<std::string>(),
              "Enter plan mode or start planning a described task");
    EXPECT_EQ(payload["builtins"][5]["description"].get<std::string>(),
              "Show LSP server status (connected/broken/not installed)");
    EXPECT_EQ(payload["builtins"][6]["description"].get<std::string>(),
              "Show the bash sandbox status, or /sandbox off|on for this session");
    // /memory 与 src/apps/tui/commands/memory_command.cpp 的 TUI 注册文案一致。
    EXPECT_EQ(payload["builtins"][7]["description"].get<std::string>(),
              "List, view, edit or forget memory; flush memory summarization; turn memory off/on for this session");
    // /swarm 与 TUI 注册文案一致(src/apps/tui/commands/swarm_mode_command.cpp)。
    EXPECT_EQ(payload["builtins"][8]["description"].get<std::string>(),
              "Show or switch swarm mode: /swarm star|mesh|off");
}

// 场景:workspace_cwd 指向某项目时,该项目 .agent/skills 下的 SKILL.md 出现在响应。
// Desktop 多 workspace 共享 daemon 时,让 workspace 自己的 skill 也能被 GET
// /api/commands 看到的关键路径(global SkillRegistry 只扫 daemon 启动 cwd 链)。
TEST_F(CommandsHandlerTest, WorkspaceCwdScansLocalSkills) {
    write_skill_md(tmp_root / ".agent" / "skills", "expander-ws-only", "ws desc");

    acecode::SkillRegistry global; // 故意不 scan,模拟 daemon 启动 cwd 不在 tmp_root
    acecode::AppConfig cfg;

    auto payload = acecode::web::build_commands_payload(
        global, std::optional<std::string>{tmp_root.string()}, &cfg);

    EXPECT_EQ(find_skill_desc(payload, "expander-ws-only").value_or(""), "ws desc");
}

// 测试 helper:在 payload.skills 中按 name 找,返回 source(找不到 → nullopt)
static std::optional<std::string> find_skill_source(const nlohmann::json& payload,
                                                     const std::string& name) {
    if (!payload.contains("skills")) return std::nullopt;
    for (const auto& s : payload["skills"]) {
        if (s["name"].get<std::string>() == name) return s.value("source", "");
    }
    return std::nullopt;
}

// 场景:用户反馈斜杠菜单「希望优先看到项目技能」,前端按 skills[].source 把项目技能
// 分组排在最前。期望:工作区自己的技能、工作区上层目录里的技能都是 project(与设置 >
// 技能的归属一致);skills.external_dirs 里的技能是 global。
// 回归:缺 source 字段时前端会把项目技能全当成全局,排到内置命令后面,第一屏看不到。
TEST_F(CommandsHandlerTest, SkillsCarryProjectOrGlobalSource) {
    const fs::path workspace = tmp_root / "app";
    write_skill_md(workspace / ".agent" / "skills", "source-project", "project");
    write_skill_md(tmp_root / ".acecode" / "skills", "source-parent-project", "parent");
    const fs::path global_root = tmp_root / "global-skills";
    write_skill_md(global_root, "source-global", "global");

    acecode::SkillRegistry global;
    acecode::AppConfig cfg;
    cfg.skills.external_dirs = {global_root.string()};
    auto payload = acecode::web::build_commands_payload(
        global, std::optional<std::string>{workspace.string()}, &cfg);

    EXPECT_EQ(find_skill_source(payload, "source-project").value_or(""), "project");
    EXPECT_EQ(find_skill_source(payload, "source-parent-project").value_or(""), "project")
        << "工作区上层目录的技能也属于项目链";
    EXPECT_EQ(find_skill_source(payload, "source-global").value_or(""), "global");
}

// 场景:显式无工作区(workspace_cwd 为空串)时没有项目链。期望:列出的技能全部是
// global,即使某个全局根的目录名长得像项目技能目录。
TEST_F(CommandsHandlerTest, NoWorkspaceSkillsAreAllGlobal) {
    const fs::path global_root = tmp_root / "looks-like-project" / ".acecode" / "skills";
    write_skill_md(global_root, "source-no-workspace", "global");

    acecode::SkillRegistry global;
    acecode::AppConfig cfg;
    cfg.skills.external_dirs = {global_root.string()};
    auto payload = acecode::web::build_commands_payload(
        global, std::optional<std::string>{std::string{}}, &cfg);

    ASSERT_TRUE(payload.contains("skills"));
    EXPECT_EQ(find_skill_source(payload, "source-no-workspace").value_or(""), "global");
    for (const auto& s : payload["skills"]) {
        EXPECT_EQ(s.value("source", ""), "global") << s.value("name", "");
    }
}

// 场景:workspace local 与 global 同名 skill,workspace 版本胜出(first-wins)。
// 这是 design.md D2 与 spec 中显式要求的合并语义。
TEST_F(CommandsHandlerTest, WorkspaceLocalSkillWinsOverGlobalSameName) {
    // 第一个 root 是 workspace,写 local 版本
    write_skill_md(tmp_root / ".agent" / "skills", "expander-shared", "from workspace");

    // global registry 用另一个 root 模拟 daemon 启动 cwd 下也有同名 skill
    fs::path global_root = tmp_root / "_other";
    fs::create_directories(global_root);
    write_skill_md(global_root, "expander-shared", "from global");
    acecode::SkillRegistry global;
    global.set_scan_roots({global_root});
    global.scan();

    acecode::AppConfig cfg;
    auto payload = acecode::web::build_commands_payload(
        global, std::optional<std::string>{tmp_root.string()}, &cfg);

    int found_count = 0;
    for (const auto& s : payload["skills"]) {
        if (s["name"].get<std::string>() == "expander-shared") {
            ++found_count;
            EXPECT_EQ(s["description"].get<std::string>(), "from workspace")
                << "workspace 版本应胜出(first-wins)";
        }
    }
    EXPECT_EQ(found_count, 1) << "去重应只剩一条 expander-shared";
}

// 场景:显式空 workspace_cwd 表示「无工作区」,只返回真正的全局 skill。
// daemon fallback registry 故意放入项目 skill,确保该分支不会把 daemon
// 启动 cwd 的项目链误当全局内容合并进来。
TEST_F(CommandsHandlerTest, EmptyWorkspaceCwdIncludesOnlyEnabledGlobalSkills) {
    const fs::path global_root = tmp_root / "global-skills";
    write_skill_md(global_root, "no-workspace-global", "global desc");
    write_skill_md(global_root, "no-workspace-disabled", "disabled desc");

    const fs::path daemon_project_root = tmp_root / "daemon-project-skills";
    write_skill_md(daemon_project_root, "daemon-project-only", "project desc");
    acecode::SkillRegistry global;
    global.set_scan_roots({daemon_project_root});
    global.scan();

    acecode::AppConfig cfg;
    cfg.skills.external_dirs = {global_root.string()};
    cfg.skills.disabled = {"no-workspace-disabled"};

    auto payload = acecode::web::build_commands_payload(
        global, std::optional<std::string>{std::string{}}, &cfg);

    ASSERT_TRUE(payload.contains("commands"));
    EXPECT_TRUE(payload["commands"].empty());
    ASSERT_TRUE(payload.contains("skills"));
    EXPECT_EQ(find_skill_desc(payload, "no-workspace-global").value_or(""),
              "global desc");
    EXPECT_FALSE(find_skill_desc(payload, "no-workspace-disabled").has_value());
    EXPECT_FALSE(find_skill_desc(payload, "daemon-project-only").has_value());
}

// 场景:装了一个带命令和技能的插件,分别在工作区里和「无工作区」时打开斜杠菜单。
// 期望:两种情形都列出插件的命令和技能,并带 plugin 字段(前端据此单独分组);普通命令与普通
// 技能没有这个字段;无工作区时 commands 里只有插件的,不带项目命令。
// 回归:无工作区时 commands 固定为空,插件命令敲得出来却在菜单里看不到。
TEST_F(CommandsHandlerTest, PluginEntriesCarryPluginNameWithAndWithoutWorkspace) {
    acecode_test::PluginTempDir plugin("commands-handler");
    plugin.write("demo/.claude-plugin/plugin.json", R"({"name":"demo"})");
    plugin.write("demo/skills/review/SKILL.md", "---\nname: review\ndescription: Review code\n---\nbody\n");
    plugin.write("demo/commands/fix.md", "---\ndescription: Fix it\n---\nFix $ARGUMENTS\n");
    acecode::plugins::InstalledPlugin record;
    record.name = "demo";
    record.install_path = acecode::path_to_utf8(plugin.root() / "demo");
    ASSERT_TRUE(acecode::plugins::put_installed_plugin(plugin.data_dir(), record));
    acecode::plugins::ScopedProcessPluginCatalog scope({plugin.data_dir(), {}, std::nullopt});

    const fs::path workspace = tmp_root / "ws";
    write_command_md(workspace, "plain-cmd", "Plain", "Do it");
    const fs::path global_root = tmp_root / "global-skills";
    write_skill_md(global_root, "plain-skill", "Plain skill");
    acecode::SkillRegistry global;
    acecode::AppConfig cfg;
    cfg.skills.external_dirs = {global_root.string()};

    const auto entry = [](const nlohmann::json& list, const std::string& name) {
        for (const auto& item : list)
            if (item.value("name", "") == name) return item;
        return nlohmann::json{};
    };
    for (const std::string cwd : {workspace.string(), std::string{}}) {
        const auto payload =
            acecode::web::build_commands_payload(global, std::optional<std::string>{cwd}, &cfg);
        EXPECT_EQ(entry(payload["commands"], "demo:fix").value("plugin", ""), "demo") << "cwd=" << cwd;
        EXPECT_EQ(entry(payload["commands"], "demo:fix").value("description", ""), "Fix it");
        EXPECT_EQ(entry(payload["skills"], "demo:review").value("plugin", ""), "demo") << "cwd=" << cwd;
        const auto skill = entry(payload["skills"], "plain-skill");
        ASSERT_TRUE(skill.is_object()) << "cwd=" << cwd;
        EXPECT_FALSE(skill.contains("plugin"));
        const auto command = entry(payload["commands"], "plain-cmd");
        EXPECT_EQ(command.is_object(), !cwd.empty());
        if (command.is_object()) EXPECT_FALSE(command.contains("plugin"));
    }
}

// 场景:本机/global skill 的 frontmatter 可能来自非 UTF-8 文件。命令 API
// 不能因为 description 中有坏字节就在 JSON dump 时 500。
TEST_F(CommandsHandlerTest, InvalidUtf8SkillDescriptionIsSanitized) {
    fs::path dir = tmp_root / ".agent" / "skills" / "general" / "bad-encoding";
    fs::create_directories(dir);
    std::ofstream ofs(dir / "SKILL.md", std::ios::binary);
    ofs << "---\n"
        << "name: bad-encoding\n"
        << "description: ";
    ofs.put(static_cast<char>(0xff));
    ofs << "\n---\n\n# bad-encoding\n";
    ofs.close();

    acecode::SkillRegistry global;
    acecode::AppConfig cfg;
    auto payload = acecode::web::build_commands_payload(
        global, std::optional<std::string>{tmp_root.string()}, &cfg);

    auto desc = find_skill_desc(payload, "bad-encoding");
    ASSERT_TRUE(desc.has_value());
    EXPECT_TRUE(acecode::is_valid_utf8(*desc));
    EXPECT_NO_THROW((void)payload.dump());
}

TEST_F(CommandsHandlerTest, Utf16LegacySkillDescriptionIsDecoded) {
    fs::path dir = tmp_root / ".agent" / "skills" / "general" / "calculator";
    fs::create_directories(dir);
    std::ofstream ofs(dir / "SKILL.md", std::ios::binary);
    ofs << utf16le_bom_bytes(
        u"name: calculator\r\n"
        u"description: A simple calculator skill\r\n"
        u"category: general\r\n"
        u"\r\n"
        u"---\r\n"
        u"\r\n"
        u"# Calculator Skill\r\n");
    ofs.close();

    acecode::SkillRegistry global;
    acecode::AppConfig cfg;
    auto payload = acecode::web::build_commands_payload(
        global, std::optional<std::string>{tmp_root.string()}, &cfg);

    auto desc = find_skill_desc(payload, "calculator");
    ASSERT_TRUE(desc.has_value());
    EXPECT_EQ(*desc, "A simple calculator skill");
    EXPECT_TRUE(acecode::is_valid_utf8(*desc));
}

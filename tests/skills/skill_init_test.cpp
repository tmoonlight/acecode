#include "config/config.hpp"
#include "skills/skill_init.hpp"
#include "skills/skill_registry.hpp"
#include "utils/paths.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <atomic>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <stdlib.h>
#endif

namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
constexpr const char* kHomeEnvName = "USERPROFILE";
#else
constexpr const char* kHomeEnvName = "HOME";
#endif

void set_env_value(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

void clear_env_value(const char* name) {
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

struct EnvSnapshot {
    std::string name;
    bool had_value = false;
    std::string value;
};

EnvSnapshot capture_env(const char* name) {
    EnvSnapshot snapshot;
    snapshot.name = name;
    if (const char* existing = std::getenv(name)) {
        snapshot.had_value = true;
        snapshot.value = existing;
    }
    return snapshot;
}

void restore_env(const EnvSnapshot& snapshot) {
    if (snapshot.had_value) {
        set_env_value(snapshot.name.c_str(), snapshot.value);
    } else {
        clear_env_value(snapshot.name.c_str());
    }
}

fs::path make_temp_root() {
    auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path root = fs::temp_directory_path() /
                    ("acecode-skill-init-test-" + std::to_string(now));
    std::error_code ec;
    fs::remove_all(root, ec);
    return root;
}

void write_skill(const fs::path& skills_root,
                 const std::string& name,
                 const std::string& description) {
    fs::path dir = skills_root / name;
    fs::create_directories(dir);
    std::ofstream ofs(dir / "SKILL.md", std::ios::binary);
    ofs << "---\n"
        << "name: " << name << "\n"
        << "description: " << description << "\n"
        << "---\n\n"
        << "# " << name << "\n";
}

class SkillInitOpencodeTest : public ::testing::Test {
protected:
    fs::path root;
    fs::path home;
    fs::path workspace;
    std::vector<EnvSnapshot> env_snapshots;

    void SetUp() override {
        acecode::reset_run_mode_for_test();
        env_snapshots = {
            capture_env(kHomeEnvName),
            capture_env("HOME"),
            capture_env("USERPROFILE"),
            capture_env("XDG_CONFIG_HOME"),
            capture_env("XDG_CACHE_HOME"),
            capture_env("OPENCODE_CONFIG_DIR"),
        };

        root = make_temp_root();
        home = root / "home";
        workspace = home / "work" / "repo";
        fs::create_directories(workspace);

        set_env_value(kHomeEnvName, home.string());
        set_env_value("HOME", home.string());
        set_env_value("USERPROFILE", home.string());
        set_env_value("XDG_CONFIG_HOME", (home / "xdg-config").string());
        set_env_value("XDG_CACHE_HOME", (home / "xdg-cache").string());
        set_env_value("OPENCODE_CONFIG_DIR", (home / "custom-opencode").string());
    }

    void TearDown() override {
        for (const auto& snapshot : env_snapshots) {
            restore_env(snapshot);
        }
        acecode::reset_run_mode_for_test();
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    void initialize(acecode::SkillRegistry& registry,
                    const acecode::AppConfig& cfg = {}) const {
        acecode::initialize_skill_registry(registry, cfg, workspace.string());
    }
};

TEST_F(SkillInitOpencodeTest, DiscoversOpencodeProjectGlobalCustomAndCacheSkillsByDefault) {
    write_skill(workspace / ".opencode" / "skills", "opencode-project", "project opencode");
    write_skill(home / "xdg-config" / "opencode" / "skills",
                "opencode-global", "global opencode");
    write_skill(home / "custom-opencode" / "skills",
                "opencode-custom", "custom opencode");
    write_skill(home / "xdg-cache" / "opencode" / "skills",
                "opencode-cache", "cache opencode");
    write_skill(workspace / ".agents" / "skills",
                "opencode-agents", "agents compat");
    write_skill(workspace / ".claude" / "skills",
                "opencode-claude", "claude compat");

    acecode::SkillRegistry registry;
    initialize(registry);

    auto expect_description = [&](const std::string& name, const std::string& description) {
        SCOPED_TRACE(name);
        auto found = registry.find(name);
        ASSERT_TRUE(found.has_value());
        EXPECT_EQ(found->description, description);
    };
    expect_description("opencode-project", "project opencode");
    expect_description("opencode-global", "global opencode");
    expect_description("opencode-custom", "custom opencode");
    expect_description("opencode-cache", "cache opencode");
    expect_description("opencode-agents", "agents compat");
    expect_description("opencode-claude", "claude compat");
}

TEST_F(SkillInitOpencodeTest, DisabledReuseOpencodeSkipsOnlyOpencodeRoots) {
    write_skill(workspace / ".acecode" / "skills", "native-skill", "native skill");
    write_skill(workspace / ".opencode" / "skills", "opencode-project", "project opencode");

    acecode::AppConfig cfg;
    cfg.skills.reuse_opencode = false;
    acecode::SkillRegistry registry;
    initialize(registry, cfg);

    ASSERT_TRUE(registry.find("native-skill").has_value());
    EXPECT_EQ(registry.find("native-skill")->description, "native skill");
    EXPECT_FALSE(registry.find("opencode-project").has_value());
}

TEST_F(SkillInitOpencodeTest, NativeProjectSkillWinsOverOpencodeProjectSkill) {
    write_skill(workspace / ".acecode" / "skills", "shared-skill", "from native acecode");
    write_skill(workspace / ".opencode" / "skills", "shared-skill", "from opencode");

    acecode::SkillRegistry registry;
    initialize(registry);

    auto found = registry.find("shared-skill");
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->description, "from native acecode");
}

TEST_F(SkillInitOpencodeTest, RuntimeAllowlistFlowsThroughInitializer) {
    write_skill(workspace / ".acecode" / "skills", "allowed-skill", "selected");
    write_skill(workspace / ".acecode" / "skills", "blocked-skill", "not selected");

    acecode::AppConfig cfg;
    cfg.skills.allowed = std::vector<std::string>{"allowed-skill"};
    acecode::SkillRegistry selected;
    initialize(selected, cfg);

    ASSERT_TRUE(selected.find("allowed-skill").has_value());
    EXPECT_FALSE(selected.find("blocked-skill").has_value());

    cfg.skills.allowed = std::vector<std::string>{};
    acecode::SkillRegistry empty;
    initialize(empty, cfg);
    EXPECT_TRUE(empty.list().empty());
}

TEST_F(SkillInitOpencodeTest, CustomScanPathsReplaceDefaultsAndPreserveInterleavedPriority) {
    const auto global = root / "custom-global";
    write_skill(global, "shared", "global first");
    write_skill(workspace / "custom-skills", "shared", "project second");
    write_skill(workspace / "custom-skills", "local", "workspace");
    write_skill(workspace.parent_path() / "custom-skills", "local", "ancestor");
    write_skill(workspace / ".acecode/skills", "excluded", "default");
    acecode::AppConfig cfg;
    cfg.skills.external_dirs = {(root / "legacy").string()};
    cfg.skills.scan_paths = std::vector<std::string>{global.string(), "custom-skills"};
    acecode::SkillRegistry registry;
    initialize(registry, cfg);
    ASSERT_TRUE(registry.find("shared"));
    EXPECT_EQ(registry.find("shared")->description, "global first");
    ASSERT_TRUE(registry.find("local"));
    EXPECT_EQ(registry.find("local")->description, "workspace");
    EXPECT_FALSE(registry.find("excluded"));
    EXPECT_EQ(acecode::global_skill_scan_roots(cfg), std::vector<fs::path>{global});
    EXPECT_EQ(acecode::skill_scan_roots(cfg, {}).size(), 1u);
    EXPECT_TRUE(acecode::project_skill_scan_roots(cfg, {}).empty());

    cfg.skills.scan_paths = std::vector<std::string>{"custom-skills", global.string()};
    initialize(registry, cfg);
    EXPECT_EQ(registry.find("shared")->description, "project second");
    const auto other = home / "other-workspace";
    fs::create_directories(other);
    acecode::initialize_skill_registry(registry, cfg, other.string());
    EXPECT_FALSE(registry.find("local"));

    cfg.skills.scan_paths = std::vector<std::string>{};
    initialize(registry, cfg);
    EXPECT_TRUE(registry.list().empty());
    cfg.skills.scan_paths.reset();
    initialize(registry, cfg);
    EXPECT_TRUE(registry.find("excluded"));
}

TEST_F(SkillInitOpencodeTest, CustomScanPathsExpandGlobalsAndSkipMissingEnvironment) {
    clear_env_value("XDG_CONFIG_HOME");
    clear_env_value("XDG_CACHE_HOME");
    clear_env_value("OPENCODE_CONFIG_DIR");
    acecode::AppConfig cfg;
    cfg.skills.scan_paths = std::vector<std::string>{
        "${ACECODE_DATA_DIR}/skills", "~/.codex/skills",
        "${XDG_CONFIG_HOME}/opencode/skills", "${XDG_CACHE_HOME}/opencode/skills",
        "${OPENCODE_CONFIG_DIR}/skills"};
    EXPECT_EQ(acecode::global_skill_scan_roots(cfg), (std::vector<fs::path>{
        home / ".acecode/skills", home / ".codex/skills",
        home / ".config/opencode/skills", home / ".cache/opencode/skills"}));
    EXPECT_TRUE(acecode::project_skill_scan_roots(cfg, workspace.string()).empty());
}

TEST_F(SkillInitOpencodeTest, EmptyCustomPathsStillAllowExpertPackageSkills) {
    const auto expert = root / "expert";
    write_skill(expert, "bundled", "expert package");
    acecode::AppConfig cfg;
    cfg.skills.scan_paths = std::vector<std::string>{};
    acecode::SkillRegistry registry;
    acecode::initialize_skill_registry(registry, cfg, workspace.string(), {expert});
    ASSERT_EQ(registry.list().size(), 1u);
    EXPECT_TRUE(registry.find("bundled"));
}

// 场景: project_skill_scan_roots / global_skill_scan_roots 的分界 ——
// 项目链根只覆盖 workspace 向上到 HOME(不含 HOME 本身),HOME 下的
// ~/.acecode/skills 与 external_dirs 只出现在全局根里。web 端
// build_skills_payload 用「scan_root ∈ project roots」判定分组,一旦
// HOME 根混进项目链,全局技能会被错标成「项目技能」。
TEST_F(SkillInitOpencodeTest, ProjectAndGlobalScanRootsAreDisjoint) {
    acecode::AppConfig cfg;
    cfg.skills.external_dirs = {(root / "external-skills").string()};

    auto project_roots = acecode::project_skill_scan_roots(cfg, workspace.string());
    auto global_roots  = acecode::global_skill_scan_roots(cfg);

    auto contains = [](const std::vector<fs::path>& roots, const fs::path& p) {
        for (const auto& r : roots) {
            if (r.lexically_normal() == p.lexically_normal()) return true;
        }
        return false;
    };

    // 项目链:workspace 与其父目录(不含 HOME 本身)
    EXPECT_TRUE(contains(project_roots, workspace / ".acecode" / "skills"));
    EXPECT_TRUE(contains(project_roots, workspace.parent_path() / ".acecode" / "skills"));
    EXPECT_FALSE(contains(project_roots, home / ".acecode" / "skills"));

    // 全局:HOME 下的 acecode/agent 根 + external_dirs
    EXPECT_TRUE(contains(global_roots, home / ".acecode" / "skills"));
    EXPECT_TRUE(contains(global_roots, home / ".agent" / "skills"));
    EXPECT_TRUE(contains(global_roots, root / "external-skills"));
    EXPECT_FALSE(contains(global_roots, workspace / ".acecode" / "skills"));
}

TEST_F(SkillInitOpencodeTest, PrependedExpertRootIsSessionScopedAndPolicyAware) {
    const fs::path expert_root = root / "expert-skills";
    write_skill(expert_root, "expert-only", "bundled by expert");
    write_skill(expert_root, "shared-skill", "expert wins");
    write_skill(workspace / ".acecode" / "skills", "shared-skill", "project loses");

    acecode::AppConfig cfg;
    acecode::SkillRegistry selected;
    acecode::initialize_skill_registry(selected, cfg, workspace.string(), {expert_root});
    ASSERT_TRUE(selected.find("expert-only").has_value());
    ASSERT_TRUE(selected.find("shared-skill").has_value());
    EXPECT_EQ(selected.find("shared-skill")->description, "expert wins");

    acecode::SkillRegistry ordinary;
    initialize(ordinary, cfg);
    EXPECT_FALSE(ordinary.find("expert-only").has_value());
    ASSERT_TRUE(ordinary.find("shared-skill").has_value());
    EXPECT_EQ(ordinary.find("shared-skill")->description, "project loses");

    cfg.skills.disabled = {"expert-only"};
    acecode::SkillRegistry disabled;
    acecode::initialize_skill_registry(disabled, cfg, workspace.string(), {expert_root});
    EXPECT_FALSE(disabled.find("expert-only").has_value());
}

TEST_F(SkillInitOpencodeTest, ExpertAllowlistOverridesGlobalPolicyAndKeepsBundledSkills) {
    const fs::path expert_root = root / "expert-skills";
    write_skill(expert_root, "bundled-skill", "bundled by expert");
    write_skill(workspace / ".acecode" / "skills",
                "selected-global", "selected");
    write_skill(workspace / ".acecode" / "skills",
                "unselected-global", "not selected");
    write_skill(workspace / ".acecode" / "skills",
                "disabled-global", "disabled");

    acecode::AppConfig cfg;
    cfg.skills.allowed = std::vector<std::string>{
        "bundled-skill",
        "selected-global",
        "unselected-global",
        "disabled-global",
    };
    cfg.skills.disabled = {"disabled-global"};

    acecode::SkillRegistry selected;
    acecode::initialize_skill_registry(
        selected, cfg, workspace.string(), {expert_root},
        std::vector<std::string>{"selected-global", "disabled-global"});

    EXPECT_TRUE(selected.find("bundled-skill").has_value());
    EXPECT_TRUE(selected.find("selected-global").has_value());
    EXPECT_FALSE(selected.find("unselected-global").has_value());
    EXPECT_TRUE(selected.find("disabled-global").has_value());

    cfg.skills.allowed = std::vector<std::string>{};
    cfg.skills.disabled = {"bundled-skill", "selected-global"};
    acecode::SkillRegistry globally_restricted;
    acecode::initialize_skill_registry(
        globally_restricted, cfg, workspace.string(), {expert_root},
        std::vector<std::string>{"selected-global"});
    EXPECT_TRUE(globally_restricted.find("selected-global").has_value());
    EXPECT_TRUE(globally_restricted.find("bundled-skill").has_value());

    acecode::SkillRegistry explicit_none;
    acecode::initialize_skill_registry(
        explicit_none, acecode::AppConfig{}, workspace.string(), {},
        std::vector<std::string>{});
    EXPECT_TRUE(explicit_none.list().empty());
}

// 场景:设置 > 技能与输入框斜杠菜单都用 skill_source 判定「项目 / 全局」。
// 期望:scan_root 写法不同(带 sub/..)但规范化后是项目根之一 → project;全局根 → global;
// 插件技能即使 scan_root 恰好与项目根相同也算 global(插件装在数据目录,与设置页一致)。
TEST(SkillSourceTest, ScanRootDecidesProjectAndPluginSkillsStayGlobal) {
    const fs::path project_root = fs::path("work") / "app" / ".acecode" / "skills";
    const auto keys = acecode::skill_root_keys({project_root});

    acecode::SkillMetadata project_skill;
    project_skill.scan_root = fs::path("work") / "app" / "sub" / ".." / ".acecode" / "skills";
    EXPECT_STREQ(acecode::skill_source(project_skill, keys), "project");

    acecode::SkillMetadata global_skill;
    global_skill.scan_root = fs::path("home") / ".acecode" / "skills";
    EXPECT_STREQ(acecode::skill_source(global_skill, keys), "global");

    acecode::SkillMetadata plugin_skill = project_skill;
    plugin_skill.plugin = "demo";
    EXPECT_STREQ(acecode::skill_source(plugin_skill, keys), "global");
}

// 安装后的首次启动会同步默认 skills。杀毒软件、同步器或另一条初始化
// 路径可能恰好在扫描期间替换目录项；这种瞬时文件系统变化只能让该项被
// 跳过，不能让 std::filesystem_error 逃出并终止整个 daemon。
TEST(SkillRegistryFilesystemRace, EntriesRemovedDuringScanDoNotThrow) {
    const fs::path root = make_temp_root();
    const fs::path churn_root = root / "churn";
    write_skill(root, "stable-skill", "stable");
    fs::create_directories(churn_root);

    std::atomic<bool> stop{false};
    std::thread churner([&] {
        std::error_code ec;
        std::size_t generation = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            const fs::path entry =
                churn_root / ("entry-" + std::to_string(generation++ % 128));
            fs::create_directories(entry, ec);
            ec.clear();
            fs::remove_all(entry, ec);
            ec.clear();
        }
    });

    acecode::SkillRegistry registry;
    registry.set_scan_roots({root});
    std::exception_ptr scan_error;
    for (int i = 0; i < 400 && !scan_error; ++i) {
        try {
            registry.scan();
        } catch (...) {
            scan_error = std::current_exception();
        }
    }

    stop.store(true, std::memory_order_relaxed);
    churner.join();
    EXPECT_EQ(scan_error, nullptr);
    EXPECT_TRUE(registry.find("stable-skill").has_value());

    std::error_code ec;
    fs::remove_all(root, ec);
}

} // namespace

// 覆盖 src/config/config.{hpp,cpp} 中本 change 新增的 memory / project_instructions
// 段的序列化与校验语义：
// - 缺省字段时,默认值符合 design D8
// - 合法/非法字段能被 validate_config 正确分流
// - filenames 为空数组时不抹掉结构体默认,保证向后兼容

#include <gtest/gtest.h>

#include "config/config.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>

using namespace acecode;

namespace {

// load_config() 与调度器重读 config.json 共用的 memory 段解析(memory_config.cpp)。
void apply_memory_section(const nlohmann::json& mj, MemoryConfig& out) {
    load_memory_config_json(mj, out);
}

// 同上,对 project_instructions 段
void apply_project_instructions_section(const nlohmann::json& pj,
                                        ProjectInstructionsConfig& out) {
    if (pj.contains("enabled") && pj["enabled"].is_boolean())
        out.enabled = pj["enabled"].get<bool>();
    if (pj.contains("max_depth") && pj["max_depth"].is_number_integer()) {
        int v = pj["max_depth"].get<int>();
        if (v > 0) out.max_depth = v;
    }
    if (pj.contains("max_bytes") && pj["max_bytes"].is_number_integer()) {
        long long v = pj["max_bytes"].get<long long>();
        if (v > 0) out.max_bytes = static_cast<std::size_t>(v);
    }
    if (pj.contains("max_total_bytes") && pj["max_total_bytes"].is_number_integer()) {
        long long v = pj["max_total_bytes"].get<long long>();
        if (v > 0) out.max_total_bytes = static_cast<std::size_t>(v);
    }
    if (pj.contains("filenames") && pj["filenames"].is_array()) {
        std::vector<std::string> fns;
        for (const auto& v : pj["filenames"]) {
            if (v.is_string()) {
                std::string s = v.get<std::string>();
                if (!s.empty()) fns.push_back(std::move(s));
            }
        }
        if (!fns.empty()) out.filenames = std::move(fns);
    }
    if (pj.contains("read_claude_md") && pj["read_claude_md"].is_boolean())
        out.read_claude_md = pj["read_claude_md"].get<bool>();
}

nlohmann::json read_json_file(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    return nlohmann::json::parse(ifs);
}

} // namespace

// 场景:memory / project_instructions 段缺失时,结构体字段全部保持默认值
TEST(ConfigMemoryDefaults, StructDefaults) {
    MemoryConfig mem;
    EXPECT_TRUE(mem.enabled);
    // openspec unify-memory-system 5.3:每个作用域的注入预算默认 8 KiB(原先整份 32 KiB)。
    EXPECT_EQ(mem.max_index_bytes, 8u * 1024);
    // 记忆摘要默认关闭,摘要模型默认「当前模型」(空)。
    EXPECT_FALSE(mem.summary.enabled);
    EXPECT_TRUE(mem.summary.model_name.empty());
    EXPECT_EQ(mem.summary.idle_minutes, 30);
    EXPECT_EQ(mem.summary.max_session_age_days, 7);

    ProjectInstructionsConfig pi;
    EXPECT_TRUE(pi.enabled);
    EXPECT_EQ(pi.max_depth, 8);
    EXPECT_EQ(pi.max_bytes, 256u * 1024);
    EXPECT_EQ(pi.max_total_bytes, 1024u * 1024);
    // 默认 filenames 顺序明确 AGENTS > AGENTS > CLAUDE
    ASSERT_EQ(pi.filenames.size(), 3u);
    EXPECT_EQ(pi.filenames[0], "AGENTS.md");
    EXPECT_EQ(pi.filenames[1], "AGENTS.md");
    EXPECT_EQ(pi.filenames[2], "CLAUDE.md");
    EXPECT_TRUE(pi.read_claude_md);
}

// 场景:显式写入 memory 段的合法值能被正确解析
TEST(ConfigMemoryParse, ExplicitFieldsAccepted) {
    auto j = nlohmann::json::parse(R"({"enabled":false,"max_index_bytes":65536})");
    MemoryConfig mem;
    apply_memory_section(j, mem);
    EXPECT_FALSE(mem.enabled);
    EXPECT_EQ(mem.max_index_bytes, 65536u);
}

// 场景:memory.summary 段的合法值、越界值与错误类型。
// 期望:合法值照读;越界值夹到允许范围;类型不对的字段忽略、保持默认。
TEST(ConfigMemoryParse, SummarySectionIsParsedAndClamped) {
    MemoryConfig mem;
    apply_memory_section(nlohmann::json::parse(
        R"({"summary":{"enabled":true,"model_name":"fast","idle_minutes":1,"max_session_age_days":365}})"), mem);
    EXPECT_TRUE(mem.summary.enabled);
    EXPECT_EQ(mem.summary.model_name, "fast");
    EXPECT_EQ(mem.summary.idle_minutes, 5);
    EXPECT_EQ(mem.summary.max_session_age_days, 90);

    MemoryConfig typed;
    apply_memory_section(nlohmann::json::parse(R"({"summary":{"enabled":"yes","idle_minutes":"x"}})"), typed);
    EXPECT_FALSE(typed.summary.enabled);
    EXPECT_EQ(typed.summary.idle_minutes, 30);
}

// 场景:写回 memory 段。期望:默认值全部省略(稀疏写回);只写改过的字段。
TEST(ConfigMemoryParse, SaveIsSparse) {
    EXPECT_TRUE(memory_config_to_json(MemoryConfig{}).empty());
    MemoryConfig changed;
    changed.summary.enabled = true;
    const auto j = memory_config_to_json(changed);
    EXPECT_EQ(j.dump(), R"({"summary":{"enabled":true}})");
}

// 场景:project_instructions 段可以关掉 CLAUDE.md fallback 读取开关
TEST(ConfigProjectInstructionsParse, ToggleSwitches) {
    auto j = nlohmann::json::parse(R"({"read_claude_md":false})");
    ProjectInstructionsConfig pi;
    apply_project_instructions_section(j, pi);
    EXPECT_FALSE(pi.read_claude_md);
    // filenames 数组没有显式传入,应保持默认三项
    EXPECT_EQ(pi.filenames.size(), 3u);
}

// 场景:自定义 filenames 顺序生效(例如团队想让 CLAUDE.md 优先)
TEST(ConfigProjectInstructionsParse, CustomFilenamesOrder) {
    auto j = nlohmann::json::parse(R"({"filenames":["CLAUDE.md","AGENTS.md"]})");
    ProjectInstructionsConfig pi;
    apply_project_instructions_section(j, pi);
    ASSERT_EQ(pi.filenames.size(), 2u);
    EXPECT_EQ(pi.filenames[0], "CLAUDE.md");
    EXPECT_EQ(pi.filenames[1], "AGENTS.md");
}

// 场景:显式给了空数组时回退到默认三项(避免 misconfig 把项目指令完全关闭)
TEST(ConfigProjectInstructionsParse, EmptyFilenamesFallsBackToDefault) {
    auto j = nlohmann::json::parse(R"({"filenames":[]})");
    ProjectInstructionsConfig pi;
    apply_project_instructions_section(j, pi);
    ASSERT_EQ(pi.filenames.size(), 3u);
    EXPECT_EQ(pi.filenames[0], "AGENTS.md");
}

// 场景:filenames 里混入空字符串时,空项被忽略,非空项正常进入
TEST(ConfigProjectInstructionsParse, FilenamesSkipsEmptyEntries) {
    auto j = nlohmann::json::parse(R"({"filenames":["","AGENTS.md",""]})");
    ProjectInstructionsConfig pi;
    apply_project_instructions_section(j, pi);
    ASSERT_EQ(pi.filenames.size(), 1u);
    EXPECT_EQ(pi.filenames[0], "AGENTS.md");
}

// 场景:validate_config 对 memory / project_instructions 非法字段的捕获
TEST(ConfigValidation, MemoryMaxIndexBytesMustBePositive) {
    AppConfig cfg;
    cfg.memory.max_index_bytes = 0;
    auto errs = validate_config(cfg);
    bool found = false;
    for (const auto& e : errs) {
        if (e.find("memory.max_index_bytes") != std::string::npos) found = true;
    }
    EXPECT_TRUE(found);
}

TEST(ConfigValidation, ProjectInstructionsMaxDepthMustBeAtLeastOne) {
    AppConfig cfg;
    cfg.project_instructions.max_depth = 0;
    auto errs = validate_config(cfg);
    bool found = false;
    for (const auto& e : errs) {
        if (e.find("max_depth") != std::string::npos) found = true;
    }
    EXPECT_TRUE(found);
}

TEST(ConfigValidation, ProjectInstructionsTotalMustNotBeLessThanPerFile) {
    AppConfig cfg;
    cfg.project_instructions.max_bytes = 1024 * 1024;
    cfg.project_instructions.max_total_bytes = 512 * 1024; // 小于 max_bytes
    auto errs = validate_config(cfg);
    bool found = false;
    for (const auto& e : errs) {
        if (e.find("max_total_bytes") != std::string::npos) found = true;
    }
    EXPECT_TRUE(found);
}

TEST(ConfigValidation, ProjectInstructionsFilenamesMustNotContainSeparators) {
    AppConfig cfg;
    cfg.project_instructions.filenames = {"AGENTS.md", "sub/CLAUDE.md"};
    auto errs = validate_config(cfg);
    bool found = false;
    for (const auto& e : errs) {
        if (e.find("path separator") != std::string::npos) found = true;
    }
    EXPECT_TRUE(found);
}

TEST(ConfigValidation, ProjectInstructionsFilenamesMustNotBeEmpty) {
    AppConfig cfg;
    cfg.project_instructions.filenames = {""};
    auto errs = validate_config(cfg);
    bool found = false;
    for (const auto& e : errs) {
        if (e.find("empty entry") != std::string::npos) found = true;
    }
    EXPECT_TRUE(found);
}

TEST(ConfigCustomInstructions, DefaultsToEmptyText) {
    AppConfig cfg;
    EXPECT_TRUE(cfg.custom_instructions.text.empty());
}

TEST(ConfigCustomInstructions, SaveOmitsEmptyAndPersistsNonEmptyText) {
    auto dir = std::filesystem::temp_directory_path() / "acecode-custom-instructions-config-test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    auto path = dir / "config.json";

    AppConfig cfg;
    save_config(cfg, path.string());
    auto empty_json = read_json_file(path);
    EXPECT_FALSE(empty_json.contains("custom_instructions"));

    cfg.custom_instructions.text = "Prefer concise Chinese replies.";
    save_config(cfg, path.string());
    auto saved_json = read_json_file(path);
    ASSERT_TRUE(saved_json.contains("custom_instructions"));
    ASSERT_TRUE(saved_json["custom_instructions"].contains("text"));
    EXPECT_EQ(saved_json["custom_instructions"]["text"].get<std::string>(),
              "Prefer concise Chinese replies.");

    cfg.custom_instructions.text.clear();
    save_config(cfg, path.string());
    auto cleared_json = read_json_file(path);
    EXPECT_FALSE(cleared_json.contains("custom_instructions"));

    std::filesystem::remove_all(dir, ec);
}

// 触发场景:设置 > 个性化把自定义指令开关关掉。
// 期望行为:落盘只写 enabled:false(默认开启时不写这个键),重新加载后仍是关闭,
//          文本保留;配置被复制成会话快照(拷贝构造 / 赋值)时开关跟着走。
// 回归:CustomInstructionsConfig 的拷贝是手写的,漏拷 enabled 会让每个会话快照
//       悄悄变回开启,开关看起来保存了却不生效。
TEST(ConfigCustomInstructions, EnabledSwitchPersistsAndSurvivesCopies) {
    auto dir = std::filesystem::temp_directory_path() / "acecode-custom-instructions-enabled-test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    auto path = dir / "config.json";

    AppConfig cfg;
    EXPECT_TRUE(cfg.custom_instructions.enabled_snapshot());
    cfg.custom_instructions.set_text("Prefer concise Chinese replies.");
    save_config(cfg, path.string());
    EXPECT_FALSE(read_json_file(path)["custom_instructions"].contains("enabled"));

    cfg.custom_instructions.set_enabled(false);
    save_config(cfg, path.string());
    auto saved_json = read_json_file(path);
    EXPECT_EQ(saved_json["custom_instructions"]["enabled"], false);
    EXPECT_EQ(saved_json["custom_instructions"]["text"], "Prefer concise Chinese replies.");

    AppConfig loaded = load_config_from_path(path.string());
    EXPECT_FALSE(loaded.custom_instructions.enabled_snapshot());
    EXPECT_EQ(loaded.custom_instructions.text_snapshot(), "Prefer concise Chinese replies.");

    CustomInstructionsConfig copied(cfg.custom_instructions);
    EXPECT_FALSE(copied.enabled_snapshot());
    CustomInstructionsConfig assigned;
    assigned = cfg.custom_instructions;
    EXPECT_FALSE(assigned.enabled_snapshot());
    AppConfig whole_copy = cfg;
    EXPECT_FALSE(whole_copy.custom_instructions.enabled_snapshot());

    std::filesystem::remove_all(dir, ec);
}

TEST(ConfigValidation, CustomInstructionsTextHasByteCap) {
    AppConfig cfg;
    cfg.custom_instructions.text.assign(kCustomInstructionsMaxBytes + 1, 'x');
    auto errs = validate_config(cfg);
    bool found = false;
    for (const auto& e : errs) {
        if (e.find("custom_instructions.text") != std::string::npos) found = true;
    }
    EXPECT_TRUE(found);
}

// 场景:validate_config 对完全默认的 AppConfig 不报任何 memory/project_instructions 错
TEST(ConfigValidation, DefaultConfigPassesNewChecks) {
    AppConfig cfg;
    auto errs = validate_config(cfg);
    for (const auto& e : errs) {
        EXPECT_EQ(e.find("memory."), std::string::npos) << e;
        EXPECT_EQ(e.find("project_instructions."), std::string::npos) << e;
    }
}

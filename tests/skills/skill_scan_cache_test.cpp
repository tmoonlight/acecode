// 覆盖 src/domain/skills/skill_scan_cache.cpp 以及它在 SkillRegistry 里的用法。
//
// 背景:技能多的时候界面卡。原来每次 list() / find() 都把每个 SKILL.md 打开、读头部、
// 解析一遍,而一次模型请求要这样做四五遍、斜杠菜单三遍、侧栏每 15 秒一遍。现在
// 没变过的文件不再打开,一段代码里的多次读取只走一遍目录。这些测试锁住两件事:
// 省掉的是重复劳动,「磁盘上改了,下一次读就看到」不能丢。

#include <gtest/gtest.h>

#include "agent/request/api_request_builder.hpp"
#include "agent/request/prompt_context_cache.hpp"
#include "skills/skill_loader.hpp"
#include "skills/skill_registry.hpp"
#include "skills/skill_scan_cache.hpp"
#include "tool/tool_executor.hpp"
#include "utils/utf8_path.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <string>

namespace fs = std::filesystem;

namespace {

using namespace acecode;

class SkillScanCacheTest : public ::testing::Test {
protected:
    void SetUp() override {
        root_ = fs::temp_directory_path() / ("ace-skill-scan-" + std::to_string(std::random_device{}()));
        fs::create_directories(root_);
        clear_skill_parse_cache();
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(root_, ec);
    }

    // 写一个技能。settled 为真时把修改时间拨到一分钟前:刚写的文件落在「静置窗口」
    // 里,按设计每次都重新解析(见 JustWrittenSkillIsParsedEveryTimeUntilItSettles)。
    static fs::path write_skill(const fs::path& scan_root, const std::string& category,
                                const std::string& name, const std::string& description,
                                bool settled = true) {
        // 目录名按 UTF-8 转成路径:直接拿窄字符串拼,Windows 上会按系统代码页解码。
        const fs::path dir = category.empty()
            ? scan_root / path_from_utf8(name)
            : scan_root / path_from_utf8(category) / path_from_utf8(name);
        fs::create_directories(dir / "references");
        {
            std::ofstream out(dir / "SKILL.md", std::ios::binary | std::ios::trunc);
            out << "---\nname: " << name << "\ndescription: " << description << "\n---\n\n# " << name << "\n";
        }
        std::ofstream(dir / "references" / "notes.md", std::ios::binary) << "notes\n";
        if (settled) {
            fs::last_write_time(dir / "SKILL.md", fs::file_time_type::clock::now() - std::chrono::minutes(1));
        }
        return dir / "SKILL.md";
    }

    static std::uint64_t parsed_by(const std::function<void()>& action) {
        const auto before = skill_file_parse_count();
        action();
        return skill_file_parse_count() - before;
    }
    static std::uint64_t walked_by(const std::function<void()>& action) {
        const auto before = skill_root_walk_count();
        action();
        return skill_root_walk_count() - before;
    }

    fs::path root_;
};

// 场景:一个扫描根下 6 个技能,先后 list()、find()、再 list()。
// 期望:第一次每个 SKILL.md 解析一次;之后文件没变,一个都不再打开,结果不变。
// 回归:用户反馈技能多了以后界面卡 —— 400 个技能时每次 list() 要重新打开并解析
// 400 个文件(每个还要做两次路径规范化),一次模型请求四五遍。
TEST_F(SkillScanCacheTest, UnchangedSkillFilesAreParsedOnce) {
    const fs::path skills = root_ / "skills";
    for (int index = 0; index < 6; ++index) {
        write_skill(skills, "cat", "skill-" + std::to_string(index), "description " + std::to_string(index));
    }
    SkillRegistry registry;
    registry.set_scan_roots({skills});

    std::vector<SkillMetadata> first, second;
    EXPECT_EQ(parsed_by([&] { first = registry.list(); }), 6u);
    ASSERT_EQ(first.size(), 6u);
    EXPECT_EQ(parsed_by([&] { EXPECT_TRUE(registry.find("skill-3").has_value()); }), 0u);
    EXPECT_EQ(parsed_by([&] { second = registry.list(); }), 0u);
    ASSERT_EQ(second.size(), 6u);
    for (std::size_t index = 0; index < first.size(); ++index) {
        EXPECT_EQ(second[index].name, first[index].name);
        EXPECT_EQ(second[index].description, first[index].description);
        EXPECT_EQ(second[index].category, "cat");
        EXPECT_EQ(second[index].skill_md_path, first[index].skill_md_path);
    }
}

// 场景:6 个技能读过一遍之后,改了其中一个的描述,新增一个技能,删掉一个技能。
// 期望:下一次 list() 就是磁盘上的最新状态(改的是新描述、新增的在、删掉的不在),
// 只解析变过的那两个文件;另一个注册表对象(另一个会话、另一次请求)共用同一份
// 解析结果,不重新解析。
TEST_F(SkillScanCacheTest, EditsAdditionsAndRemovalsShowOnTheNextReadAndOnlyTheyAreParsed) {
    const fs::path skills = root_ / "skills";
    for (int index = 0; index < 6; ++index) {
        write_skill(skills, "cat", "skill-" + std::to_string(index), "description " + std::to_string(index));
    }
    SkillRegistry registry;
    registry.set_scan_roots({skills});
    ASSERT_EQ(registry.list().size(), 6u);

    const fs::path edited = write_skill(skills, "cat", "skill-2", "rewritten description");
    // 与上一版的修改时间错开(都拨到了「一分钟前」,两次调用之间只差几毫秒也算变了,
    // 这里显式再错开一点,不依赖时钟精度)。
    fs::last_write_time(edited, fs::file_time_type::clock::now() - std::chrono::seconds(30));
    write_skill(skills, "cat", "skill-new", "added later");
    fs::remove_all(skills / "cat" / "skill-5");

    std::vector<SkillMetadata> rows;
    EXPECT_EQ(parsed_by([&] { rows = registry.list(); }), 2u);
    ASSERT_EQ(rows.size(), 6u);
    EXPECT_EQ(registry.find("skill-2")->description, "rewritten description");
    EXPECT_TRUE(registry.find("skill-new").has_value());
    EXPECT_FALSE(registry.find("skill-5").has_value());

    SkillRegistry another;
    another.set_scan_roots({skills});
    EXPECT_EQ(parsed_by([&] { EXPECT_EQ(another.list().size(), 6u); }), 0u);
}

// 场景:一个刚写完(不到 3 秒)的 SKILL.md 被读了一次;随后它被改成一样长的另一段
// 内容,而文件的修改时间和原来完全相同(时间戳粒度粗的文件系统上,同一个 tick 内
// 连写两次就是这样:FAT 是 2 秒,有的网络盘 1 秒)。
// 期望:读到的是新内容。刚写完的文件每次都重新解析,等它静置够久,解析结果才算数。
// 这条保证「改了就能看到」不会因为缓存而变成「有时看不到」。
TEST_F(SkillScanCacheTest, JustWrittenSkillIsParsedEveryTimeUntilItSettles) {
    const fs::path skills = root_ / "skills";
    const fs::path file = write_skill(skills, "", "fresh", "description AAAA", /*settled=*/false);
    // 把修改时间定在「现在」之后一点:无论测试机多慢,读它的那一刻它都还没静置够
    // (修改时间比本机时钟还新,同样不算静置:时钟比本机快的网络盘就是这样)。
    const auto written_at = fs::file_time_type::clock::now() + std::chrono::minutes(10);
    fs::last_write_time(file, written_at);
    SkillRegistry registry;
    registry.set_scan_roots({skills});
    ASSERT_EQ(registry.find("fresh")->description, "description AAAA");
    EXPECT_EQ(parsed_by([&] { registry.list(); }), 1u); // 还没静置,再读一次仍然解析

    write_skill(skills, "", "fresh", "description BBBB", /*settled=*/false);
    fs::last_write_time(file, written_at); // 大小、修改时间都和上一版一样
    EXPECT_EQ(registry.find("fresh")->description, "description BBBB");
}

// 场景:扫描根下有 SKILL.md 直接放在一级目录里的技能(没有分类),也有放在
// 「分类 / 技能」两级目录里的;还有一个中文分类名。
// 期望:分类取「技能目录相对扫描根的第一段」,一级目录的技能分类为空,中文原样保留。
// 分类原先靠 fs::relative 算(两边各做一次路径规范化、各开一次文件句柄),现在按
// 字面取,结果必须一样。
TEST_F(SkillScanCacheTest, CategoryComesFromThePathBelowTheScanRoot) {
    const fs::path skills = root_ / "skills";
    write_skill(skills, "", "flat-skill", "no category");
    write_skill(skills, "engineering", "nested-skill", "has category");
    write_skill(skills, u8"中文分类", "cjk-skill", "cjk category");

    SkillRegistry registry;
    registry.set_scan_roots({skills});
    EXPECT_EQ(registry.find("flat-skill")->category, "");
    EXPECT_EQ(registry.find("nested-skill")->category, "engineering");
    EXPECT_EQ(registry.find("cjk-skill")->category, u8"中文分类");
    // 不经过缓存的那条路(load_skill_from_dir)给出同样的分类。
    EXPECT_EQ(load_skill_from_dir(skills / "engineering" / "nested-skill", skills)->category, "engineering");
    EXPECT_EQ(load_skill_from_dir(skills / path_from_utf8(u8"中文分类") / "cjk-skill", skills)->category,
              u8"中文分类");
    EXPECT_EQ(load_skill_from_dir(skills / "flat-skill", skills)->category, "");
}

// 场景:一个技能的脚本带着自己的依赖目录(node_modules、.venv、__pycache__),依赖包里
// 恰好也有一个叫 SKILL.md 的文件;另一个技能放在名字普通的子目录里。
// 期望:扫描不往依赖目录里走 —— 里面的 SKILL.md 不会被当成技能;普通子目录照常
// 往下找(「分类 / 技能」之外更深的嵌套一直是支持的)。
// 原因:依赖目录里不会有技能,却动辄上万个文件;技能多、又带依赖时,光是把这些
// 目录枚举一遍就是每次扫描的主要开销。
TEST_F(SkillScanCacheTest, DependencyDirectoriesAreNotWalked) {
    const fs::path skills = root_ / "skills";
    write_skill(skills, "tools", "with-deps", "has bundled dependencies");
    const fs::path with_deps = skills / "tools" / "with-deps";
    write_skill(with_deps / "scripts" / "node_modules", "some-package", "stray", "not a skill");
    write_skill(with_deps / ".venv" / "lib", "", "stray-venv", "not a skill");
    write_skill(with_deps / "scripts" / "__pycache__", "", "stray-cache", "not a skill");
    write_skill(with_deps / "extras", "", "nested-skill", "a real nested skill");

    SkillRegistry registry;
    registry.set_scan_roots({skills});
    std::vector<std::string> names;
    for (const auto& skill : registry.list()) names.push_back(skill.name);
    EXPECT_EQ(names, (std::vector<std::string>{"nested-skill", "with-deps"}));
}

// 场景:两个扫描根(项目技能、全局技能)。一段代码在扫描作用域里连着 list()、
// find()、list(),并且用了两个注册表对象(斜杠命令接口就是这样:工作区注册表和
// 全局注册表的扫描根大半重合);作用域结束后再 list() 一次。
// 期望:作用域里每个根只走一遍目录(两个根 = 2 次),作用域结束后恢复成每次读都走。
// 回归:斜杠菜单每打开一次走 3 遍、技能列表接口 2 遍、skill_view 工具 3 遍。
TEST_F(SkillScanCacheTest, ScanScopeWalksEachRootOnceAcrossRegistries) {
    const fs::path project = root_ / "project-skills";
    const fs::path global = root_ / "global-skills";
    write_skill(project, "", "project-skill", "from the project");
    write_skill(global, "", "global-skill", "from the user");
    SkillRegistry workspace;
    workspace.set_scan_roots({project, global});
    SkillRegistry global_only;
    global_only.set_scan_roots({global});

    EXPECT_EQ(walked_by([&] {
        SkillScanScope scope;
        EXPECT_EQ(workspace.list().size(), 2u);
        EXPECT_TRUE(workspace.find("project-skill").has_value());
        EXPECT_EQ(global_only.list().size(), 1u);
        EXPECT_EQ(workspace.list().size(), 2u);
        SkillScanScope nested; // 嵌套的作用域沿用外层的结果
        EXPECT_TRUE(global_only.find("global-skill").has_value());
    }), 2u);

    EXPECT_EQ(walked_by([&] { workspace.list(); }), 2u);
    EXPECT_EQ(walked_by([&] { workspace.find("global-skill"); }), 2u);
}

// 场景:扫描作用域存活期间磁盘上新增了一个技能。
// 期望:作用域里的读取看到的是同一份目录状态(看不到新技能);作用域一结束,下一次
// 读取就看到。作用域只包住「组一次请求」「答一次接口」这样的一小段同步代码,这段
// 代码里前后几次读到不同的目录状态反而是坏事。
TEST_F(SkillScanCacheTest, ScanScopeKeepsOneViewAndEndsWithIt) {
    const fs::path skills = root_ / "skills";
    write_skill(skills, "", "first", "already there");
    SkillRegistry registry;
    registry.set_scan_roots({skills});
    {
        SkillScanScope scope;
        ASSERT_EQ(registry.list().size(), 1u);
        write_skill(skills, "", "second", "created meanwhile");
        EXPECT_EQ(registry.list().size(), 1u);
        EXPECT_FALSE(registry.find("second").has_value());
    }
    EXPECT_EQ(registry.list().size(), 2u);
    EXPECT_TRUE(registry.find("second").has_value());
}

// 场景:组一次模型请求(ApiRequestBuilder::capture)。里面要读技能目录的地方有:
// 画图说明里查 inline-visuals 技能在不在、休眠技能名单、两份技能索引。
// 期望:整次 capture 只把每个扫描根走一遍;initial_context(压缩用的初始上下文)同理。
// 回归:原来一次 capture 整扫四五遍,400 个技能时每一步模型请求都要先重新解析
// 约两千次 SKILL.md。
TEST_F(SkillScanCacheTest, BuildingOneModelRequestWalksTheSkillRootOnce) {
    const fs::path skills = root_ / "skills";
    for (int index = 0; index < 5; ++index) {
        write_skill(skills, "cat", "skill-" + std::to_string(index), "description " + std::to_string(index));
    }
    auto registry = std::make_shared<SkillRegistry>();
    registry->set_scan_roots({skills});

    ToolExecutor tools;
    agent::PromptContextCache cache;
    agent::ApiRequestBuilder builder(tools, cache);
    agent::RequestContextOptions options;
    options.cwd = path_to_utf8(root_);
    options.git_config.emplace();
    options.git_config->enabled = false;
    options.project_config.emplace();
    options.project_config->enabled = false;
    options.memory_config.emplace();
    options.memory_config->enabled = false;
    options.skills = registry;
    // 让画图说明那一支也去查技能目录(Web 界面 + 开启对话内可视化)。
    options.diagram_surface = DiagramSurface::Web;
    options.inline_visuals_enabled = true;

    ChatMessage user;
    user.role = "user";
    user.content = "request";
    agent::RequestBuildInputs inputs;
    EXPECT_EQ(walked_by([&] { inputs = builder.capture(options, {user}, false); }), 1u);
    EXPECT_NE(inputs.skills.content.find("skill-3"), std::string::npos);
    EXPECT_EQ(walked_by([&] { builder.initial_context(options); }), 1u);
    // 第二次请求:文件都没变,一个 SKILL.md 都不再打开。
    EXPECT_EQ(parsed_by([&] { builder.capture(options, {user}, false); }), 0u);
}

} // namespace

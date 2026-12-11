#include <gtest/gtest.h>

#include "skills/default_skill_seeder.hpp"
#include "skills/skill_registry.hpp"
#include "test_support/repo_root.hpp"
#include "utils/uuid.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

TEST(ScheduledTaskSeed, UpgradeInstallsDiscoverableSkillWithoutChangingUserOverride) {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("acecode-scheduled-seed-" + acecode::generate_uuid());
    const auto packaged = acecode::test_support::find_repo_root(__FILE__) / "assets" / "seed";
    fs::create_directories(root);
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code error; fs::remove_all(path, error); }
    } cleanup{root};
    std::ofstream(root / "seed.version") << "2026-09-28.1\n";
    const auto installed = acecode::reconcile_default_global_skills(root, packaged / "skills");
    ASSERT_TRUE(installed.error.empty()) << installed.error;
    EXPECT_TRUE(installed.version_written);
    acecode::SkillRegistry registry;
    registry.set_scan_roots({root / "skills"});
    registry.scan();
    const auto meta = registry.find("scheduled-task");
    ASSERT_TRUE(meta);
    EXPECT_EQ(meta->command_key, "scheduled-task");
    EXPECT_FALSE(registry.read_skill_body("scheduled-task").empty());

    const auto skill_path = root / "skills" / "acecode" / "scheduled-task" / "SKILL.md";
    const std::string custom = "---\nname: scheduled-task\ndescription: Custom scheduling\n---\nMy instructions\n";
    std::ofstream(skill_path, std::ios::binary) << custom;
    const auto repeated = acecode::reconcile_default_global_skills(root, packaged / "skills");
    EXPECT_TRUE(repeated.error.empty()) << repeated.error;
    registry.scan();
    EXPECT_EQ(registry.read_skill_text("scheduled-task"), custom);
}

// 触发场景:用户机器上已经装着上一版 scheduled-task 技能(只讲创建,正文写着“修改、删除
// 去页面做”),升级到带查看 / 修改 / 删除工具的版本。这次技能的 source_id 没有变。
// bug 表现(旧说明没被换掉时):三个新工具开放了,模型却照旧说明把用户支到页面去。
// 期望:没被用户改过的已装技能换成新说明——判定靠已装内容与上次安装记录一致,不靠
// source_id;新说明提到三个新工具,frontmatter 里也有“修改”“删除”,模型才会去加载它。
TEST(ScheduledTaskSeed, UpgradeReplacesThePreviousCreateOnlyInstructions) {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("acecode-scheduled-upgrade-" + acecode::generate_uuid());
    const auto packaged = acecode::test_support::find_repo_root(__FILE__) / "assets" / "seed";
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code error; fs::remove_all(path, error); }
    } cleanup{root};
    const auto read = [](const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    const auto write = [](const fs::path& path, const std::string& bytes) {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << bytes;
    };
    const fs::path home = root / "home";
    const fs::path previous = root / "previous-seed";
    fs::create_directories(home);
    fs::copy(packaged, previous, fs::copy_options::recursive);
    write(previous / "seed.version", "2026-12-09.1\n");
    const fs::path relative = fs::path("skills") / "acecode" / "scheduled-task" / "SKILL.md";
    const std::string previous_skill =
        "---\nname: scheduled-task\ndescription: 创建 ACECode 内置定时任务。\n---\n"
        "任务在现有“定时任务”页面查看、修改、停用和删除。\n";
    write(previous / relative, previous_skill);

    const auto initial = acecode::reconcile_default_global_skills(home, previous / "skills");
    ASSERT_TRUE(initial.error.empty()) << initial.error;
    ASSERT_EQ(read(home / relative), previous_skill);

    const auto upgraded = acecode::reconcile_default_global_skills(home, packaged / "skills");
    ASSERT_TRUE(upgraded.error.empty()) << upgraded.error;
    EXPECT_TRUE(upgraded.version_written);
    const auto installed = read(home / relative);
    EXPECT_EQ(installed, read(packaged / relative));
    for (const char* tool : {"list_scheduled_tasks", "update_scheduled_task", "delete_scheduled_task"}) {
        EXPECT_NE(installed.find(tool), std::string::npos) << tool;
    }
    const auto description_end = installed.find("\n---", 4);
    ASSERT_NE(description_end, std::string::npos);
    const auto frontmatter = installed.substr(0, description_end);
    EXPECT_NE(frontmatter.find("修改"), std::string::npos);
    EXPECT_NE(frontmatter.find("删除"), std::string::npos);
}

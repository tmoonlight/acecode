#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace acecode {

struct SkillMetadata {
    std::string name;              // Normalized skill name (from frontmatter, or dir name)
    std::string command_key;       // Kebab-case command key (e.g. "my-plan" -> "/my-plan")
    std::string description;       // Short description shown in skills_list / /help
    std::string when_to_use;        // Optional trigger condition (frontmatter whenToUse / when_to_use)
    std::string category;          // First-level directory under skills root, or "" if flat
    std::filesystem::path skill_md_path; // Absolute path to SKILL.md
    std::filesystem::path skill_dir;     // Absolute path to the skill directory
    std::filesystem::path scan_root;     // The scan root this skill was discovered under
    std::vector<std::string> platforms;  // Empty = all platforms
    std::vector<std::string> tags;
    // 来自插件的技能:插件名(name 已带「插件名:」前缀),以及读取正文时要替换的
    // ${CLAUDE_PLUGIN_ROOT} 等变量。普通技能两者都为空。
    std::string plugin;
    std::map<std::string, std::string> text_substitutions;
};

} // namespace acecode

#pragma once

#include "skill_metadata.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace acecode {

// Load frontmatter-only metadata for a skill directory. Returns nullopt when
// SKILL.md is missing, unreadable, or fails all parse attempts.
std::optional<SkillMetadata> load_skill_from_dir(const std::filesystem::path& dir,
                                                 const std::filesystem::path& scan_root);

// 解析一个已知是普通文件的 SKILL.md(调用方刚从目录枚举里拿到它,不再探测一次)。
// 读不出内容时返回 nullopt 并把 *unreadable 置真:那可能只是一时被占用,调用方
// 不该把这次失败记成「这个文件不是技能」。
std::optional<SkillMetadata> parse_skill_file(const std::filesystem::path& skill_md,
                                              const std::filesystem::path& dir,
                                              const std::filesystem::path& scan_root,
                                              bool* unreadable = nullptr);

// Return the current runtime OS identifier used for platform filtering
// ("windows", "macos", "linux", or "unknown").
std::string current_platform_identifier();

// Return true when the skill is compatible with the current platform. Empty
// platforms list is treated as "all platforms".
bool skill_matches_platform(const std::vector<std::string>& platforms);

// Convert a skill name to its kebab-case slash-command key. Lowercases,
// replaces spaces/underscores with '-', strips characters outside [a-z0-9-],
// and collapses runs of hyphens. Returns empty string when nothing usable
// remains.
std::string normalize_skill_command_key(const std::string& name);

// 插件技能的命令键:规整后的插件名 + ':' + 规整后的技能名。普通技能的命令键
// 不经过这里,保持原样。
std::string plugin_skill_command_key(const std::string& plugin, const std::string& skill);

// 把 SKILL.md 正文里的插件变量替换掉(普通技能原样返回)。
std::string apply_skill_text_substitutions(const SkillMetadata& meta, std::string text);

} // namespace acecode

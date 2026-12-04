#pragma once

// 从 Claude Code 迁移插件:读 ~/.claude/plugins/installed_plugins.json 列出已装插件,
// 选中的插件按普通安装复制进 ACECode(来源记为 claude,不再依赖 Claude 的目录)。
// 不自动读取:用户在 ACECode 里明确选择后才导入。

#include "plugin_install/plugin_install.hpp"

#include <optional>
#include <string>
#include <vector>

namespace acecode::plugins {

struct ClaudePluginCandidate {
    std::string id;            // name@marketplace
    std::string name;
    std::string marketplace;
    std::string version;
    std::string scope;         // user | project | local
    std::string install_path;
    bool exists = false;
    std::optional<bool> enabled_in_claude;
    std::string acecode_name;  // 导入后在 ACECode 里的名字
    bool imported = false;     // ACECode 里已有同名插件
};

// CLAUDE_CONFIG_DIR 优先,否则 ~/.claude。
std::string default_claude_home();

std::vector<ClaudePluginCandidate> list_claude_plugins(const std::string& data_dir,
                                                       const std::string& claude_home = {});

InstallOutcome import_claude_plugin(const std::string& data_dir,
                                    const std::string& id,
                                    const std::string& claude_home = {});

nlohmann::json claude_candidate_to_json(const ClaudePluginCandidate& candidate);

} // namespace acecode::plugins

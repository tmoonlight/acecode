#pragma once

// 插件目录里的组件发现:技能、命令、子代理定义、钩子、MCP 服务器、特效。
// 只读磁盘,不执行任何东西。

#include "plugins/plugin_manifest.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace acecode::plugins {

struct PluginSkill {
    std::string name;            // 不带插件前缀
    std::filesystem::path dir;   // 含 SKILL.md 的目录
};

struct PluginCommand {
    std::string name;            // 不带插件前缀;子目录用 ':' 连接
    std::filesystem::path file;
    std::string description;
    std::string argument_hint;
    std::string body;            // frontmatter 之后的正文,未做变量替换
};

struct PluginAgent {
    std::string name;
    std::string description;
    std::filesystem::path file;
};

struct PluginEffect {
    EffectSpec spec;
    std::filesystem::path page;  // 已解析的绝对路径
};

struct PluginComponents {
    std::vector<PluginSkill> skills;
    std::vector<PluginCommand> commands;
    std::vector<PluginAgent> agents;
    // 合并后的钩子定义 {"hooks": {Event: [groups...]}};没有钩子时为 null。
    nlohmann::json hooks;
    std::vector<std::filesystem::path> hook_files;
    // 已翻译成 ACECode MCP 配置格式的服务器表(键是不带前缀的服务器名),
    // 未做变量替换。
    nlohmann::json mcp_servers = nlohmann::json::object();
    std::vector<PluginEffect> effects;
    std::vector<ManifestDiagnostic> diagnostics;
};

PluginComponents discover_plugin_components(const std::filesystem::path& plugin_root,
                                            const PluginManifest& manifest);

// 把一份 Claude / ACECode 写法的 MCP 服务器定义翻译成 ACECode 的配置格式。
// 失败返回 null,并在 diagnostics 里写明原因。
nlohmann::json translate_mcp_server(const std::string& name,
                                    const nlohmann::json& server,
                                    std::vector<ManifestDiagnostic>& diagnostics);

} // namespace acecode::plugins

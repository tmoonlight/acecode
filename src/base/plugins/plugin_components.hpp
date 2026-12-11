#pragma once

// 插件目录里的组件发现:技能、命令、子代理定义、钩子、MCP 服务器、特效、消息通道。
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

// 插件根目录的消息通道清单(格式见 docs/channel-platform-plugin.md)。这里只取展示要用的
// 字段并做基本检查;完整校验与平台注册在消息通道宿主里(base 层不认识平台表)。
inline constexpr const char* kPluginChannelManifestFile = "channel-platform.json";
inline constexpr const char* kPluginChannelManifestSchema = "acecode.channel-platform.v1";

struct PluginChannel {
    std::string name;                 // 平台名
    std::string label;                // 卡片上的名字
    std::string command;              // 清单里的原文(相对插件根目录或绝对路径)
    std::vector<std::string> args;
    std::filesystem::path manifest;   // 清单文件的绝对路径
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
    // 目前一个插件最多一个通道(根目录的那份清单)。
    std::vector<PluginChannel> channels;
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

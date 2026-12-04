#pragma once

// 插件说明文件(plugin.json)的解析。
//
// 查找顺序:.acecode-plugin/plugin.json → .claude-plugin/plugin.json →
// .codex-plugin/plugin.json → 根目录 plugin.json(Agent Plugins 格式,必须带
// agent-plugins.org 的 $schema)。都没有时,只要目录里有约定子目录也当作插件,
// 名字取文件夹名。字段与 Claude Code 的 plugin.json 兼容,ACECode 独有的字段
// (displayName / effects)只在 .acecode-plugin/plugin.json 里生效。

#include <nlohmann/json.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace acecode::plugins {

enum class ManifestFormat {
    AceCode,
    Claude,
    Codex,
    AgentPlugins,
    Convention,
};

const char* to_string(ManifestFormat format);

// Claude userConfig 的一项。type 取 string / number / boolean / directory / file。
struct UserConfigOption {
    std::string key;
    std::string type = "string";
    std::string title;
    std::string description;
    bool required = false;
    bool sensitive = false;
    bool multiple = false;
    nlohmann::json default_value; // null = 未声明默认值
    std::optional<double> min;
    std::optional<double> max;
};

// ACECode 扩展:在某个时机全屏播放的页面(只在 .acecode-plugin 里生效)。
struct EffectSpec {
    std::string name;
    std::string page;                 // 插件内相对路径
    std::vector<std::string> events;  // 目前只认 "Stop"(用户发起的一轮对话结束)
    int duration_ms = 4000;
    std::string option;               // 由哪个 boolean 选项控制,空 = 始终播放
};

struct ManifestDiagnostic {
    std::string severity; // "error" | "warning"
    std::string code;
    std::string message;
};

struct PluginManifest {
    std::string name;
    std::string display_name;
    std::string version;
    std::string description;
    std::string author;
    std::string homepage;
    std::string repository;
    std::string license;
    std::vector<std::string> keywords;
    ManifestFormat format = ManifestFormat::Convention;
    std::string manifest_path; // 相对插件根目录,Convention 时为空

    // 在约定目录之外追加的组件路径(相对插件根目录)。
    std::vector<std::string> skill_paths;
    std::vector<std::string> command_paths;
    std::vector<std::string> agent_paths;
    std::vector<std::string> hooks_paths;
    std::optional<nlohmann::json> hooks_inline;
    std::vector<std::string> mcp_paths;
    std::optional<nlohmann::json> mcp_inline;

    std::vector<UserConfigOption> user_config;
    std::vector<EffectSpec> effects;

    // ACECode 不支持、已忽略的字段(lspServers / outputStyles / channels ...)。
    std::vector<std::string> ignored_fields;
};

struct ManifestLoadResult {
    std::optional<PluginManifest> manifest;
    std::vector<ManifestDiagnostic> diagnostics;
    bool has_error() const;
};

// 插件名:小写字母、数字、连字符,1 到 64 个字符,字母开头。
bool is_valid_plugin_name(const std::string& name);
// 会和内置斜杠命令冲突的名字(btw / side / turn 等)。
bool is_reserved_plugin_name(const std::string& name);
// 把任意文件夹名或旧插件名规整成合法插件名;规整不出来时返回空串。
std::string normalize_plugin_name(const std::string& raw);

// 只解析说明文件 JSON(测试与校验用),root 用于检查追加路径不越界。
ManifestLoadResult parse_plugin_manifest_json(const nlohmann::json& root_json,
                                              ManifestFormat format,
                                              const std::filesystem::path& plugin_root,
                                              const std::string& fallback_name);

ManifestLoadResult load_plugin_manifest(const std::filesystem::path& plugin_root);

// 解析插件内的相对路径。接受 "./x" 或 "x";绝对路径、".."、经链接跳出插件
// 根目录的路径都返回 nullopt。比较前两侧都先规整(用户目录可能是 junction)。
std::optional<std::filesystem::path> resolve_contained_path(
    const std::filesystem::path& plugin_root,
    const std::string& relative);

} // namespace acecode::plugins

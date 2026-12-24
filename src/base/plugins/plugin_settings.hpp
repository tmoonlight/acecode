#pragma once

// 插件的工作区级启用,照 Claude Code 的分层:
//   全局(installed.json 的 enabled) < 项目 <根>/.acecode/settings.json < 本机 <根>/.acecode/settings.local.json
// 后两个文件的 enabledPlugins 是 {"插件名": true|false},也接受 Claude 的 "名字@市场" 写法。
// 项目根目录与 .acecode/mcp.json 用同一个规则(utils/project_root)。根目录的 .acecode 正好
// 是 ACECode 数据目录时(cwd 就是用户目录)不算工作区,不读也不写。
//
// ACECode 没有「工作区信任」:项目文件随仓库带进来就会生效。项目层只能启停已经安装的插件,
// 不会安装任何东西;插件钩子仍要逐条审核。

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace acecode::plugins {

std::string plugin_file_fingerprint(const std::string& path);
std::string plugin_file_fingerprint(std::filesystem::file_time_type modified, std::uintmax_t size);

enum class PluginScope { User, Project, Local };

const char* to_string(PluginScope scope);
std::optional<PluginScope> parse_plugin_scope(const std::string& text);

struct WorkspacePluginSettings {
    std::string project_root;            // 空 = 没有工作区层
    std::string project_settings_path;
    std::string local_settings_path;
    std::map<std::string, bool> project; // 键已规整成插件名
    std::map<std::string, bool> local;
    std::string fingerprint;             // 两个文件的修改时间与大小,快照缓存用
};

WorkspacePluginSettings read_workspace_plugin_settings(const std::string& cwd,
                                                       const std::string& data_dir);

struct EffectiveEnabled {
    bool enabled = true;
    PluginScope source = PluginScope::User;
};

EffectiveEnabled effective_plugin_enabled(bool user_enabled,
                                          const WorkspacePluginSettings& settings,
                                          const std::string& name);

// 写项目或本机层(scope 不能是 User)。value 为 nullopt 时删掉这个键(跟随上一级)。
// 只改 enabledPlugins 里这一个键,保留文件里其它内容,原子写入;文件不是合法 JSON 时拒绝写入。
// 写成功后让进程级插件快照失效;手改文件则在下一次检查(约 1 秒)时被发现。
bool write_workspace_plugin_setting(const std::string& cwd,
                                    const std::string& data_dir,
                                    PluginScope scope,
                                    const std::string& name,
                                    std::optional<bool> value,
                                    std::string* error = nullptr);

// "名字@市场" → "名字",并规整成合法插件名;规整不出来返回空串。
std::string plugin_name_from_setting_key(const std::string& key);

} // namespace acecode::plugins

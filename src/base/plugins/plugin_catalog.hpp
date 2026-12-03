#pragma once

// 已启用插件的目录(catalog):把安装记录、说明文件、组件、选项合成一份只读快照,
// 供技能、命令、钩子、MCP、特效各处读取。
//
// 进程级快照默认关闭:daemon / TUI / headless 三个入口各自显式开启
// (enable_process_plugin_catalog),测试用 ScopedProcessPluginCatalog。没开启时
// process_plugin_catalog() 返回空指针,各消费点表现得和没有插件一样。

#include "plugins/plugin_components.hpp"
#include "plugins/plugin_manifest.hpp"
#include "plugins/plugin_store.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace acecode::plugins {

struct LoadedPlugin {
    std::string name;
    PluginManifest manifest;
    PluginComponents components;
    std::filesystem::path root;
    std::filesystem::path data_dir;
    nlohmann::json options = nlohmann::json::object(); // 已补齐默认值
    bool dev = false;          // 来自 --plugin-dir,只在本次进程里生效
    InstalledPlugin record;    // dev 插件为空
};

struct PluginCatalog {
    std::string data_dir;
    std::vector<LoadedPlugin> plugins; // 只含已启用的插件

    const LoadedPlugin* find(const std::string& name) const;
};

// 读一次磁盘,组出已启用插件。dev_dirs 里的目录直接当作已启用插件加载,
// 名字和已安装插件冲突时以 dev 为准。
PluginCatalog load_plugin_catalog(const std::string& data_dir,
                                  const std::vector<std::string>& dev_dirs = {});

// 加载单个插件(不看是否启用),供详情、校验、安装预览使用。
std::optional<LoadedPlugin> load_plugin_at(const std::string& data_dir,
                                           const std::filesystem::path& root,
                                           const InstalledPlugin* record,
                                           std::vector<ManifestDiagnostic>* diagnostics = nullptr);

// ${ACECODE_PLUGIN_ROOT} / ${CLAUDE_PLUGIN_ROOT} / ${PLUGIN_ROOT} / *_DATA /
// ${user_config.KEY} 的替换。路径一律用正斜杠(和 Claude Code 在 Windows 上一致)。
// skill_dir 非空时同时替换 ${CLAUDE_SKILL_DIR}。
std::string substitute_plugin_variables(const std::string& text,
                                        const LoadedPlugin& plugin,
                                        const std::filesystem::path& skill_dir = {});
std::map<std::string, std::string> plugin_text_substitutions(
    const LoadedPlugin& plugin,
    const std::filesystem::path& skill_dir = {});

// 钩子进程的环境变量:ACECODE_PLUGIN_ROOT / ACECODE_PLUGIN_DATA 及 CLAUDE_* 别名,
// 以及每个选项的 ACECODE_PLUGIN_OPTION_<KEY> / CLAUDE_PLUGIN_OPTION_<KEY>。
std::map<std::string, std::string> plugin_hook_environment(const LoadedPlugin& plugin);

// 运行时使用的 MCP 服务器表:键是「插件名:服务器名」,已做变量替换。
nlohmann::json plugin_runtime_mcp_servers(const LoadedPlugin& plugin);
std::string plugin_mcp_server_id(const std::string& plugin, const std::string& server);

// 技能 / 命令的完整名字:「插件名:名字」。
std::string plugin_qualified_name(const std::string& plugin, const std::string& name);

struct ProcessPluginCatalogOptions {
    std::string data_dir;
    std::vector<std::string> dev_dirs;
    // nullopt = 插件 MCP 全部可用;有值时只放行列出的服务器 id(headless 的 --enable-mcp)。
    std::optional<std::set<std::string>> mcp_allow;
};

void enable_process_plugin_catalog(ProcessPluginCatalogOptions options);
void disable_process_plugin_catalog();
bool process_plugin_catalog_enabled();
// 安装记录变化后(安装 / 卸载 / 启停 / 改选项)调用,下次读取立即重建。
void invalidate_process_plugin_catalog();
// 未开启时返回空指针。按安装记录的修改时间自动刷新,dev 目录最多每 2 秒重扫一次。
std::shared_ptr<const PluginCatalog> process_plugin_catalog();
// 进程级快照里应当接入 MCP 运行时的服务器(已按 mcp_allow 过滤)。
nlohmann::json process_plugin_mcp_servers();

class ScopedProcessPluginCatalog {
public:
    explicit ScopedProcessPluginCatalog(ProcessPluginCatalogOptions options);
    ~ScopedProcessPluginCatalog();
    ScopedProcessPluginCatalog(const ScopedProcessPluginCatalog&) = delete;
    ScopedProcessPluginCatalog& operator=(const ScopedProcessPluginCatalog&) = delete;
};

} // namespace acecode::plugins

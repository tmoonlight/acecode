#pragma once

// 已启用插件的目录(catalog):把安装记录、说明文件、组件、选项合成一份只读快照,
// 供技能、命令、钩子、MCP、特效各处读取。
//
// 进程级快照默认关闭:daemon / TUI / headless 三个入口各自显式开启
// (enable_process_plugin_catalog),测试用 ScopedProcessPluginCatalog。没开启时
// process_plugin_catalog() 返回空指针,各消费点表现得和没有插件一样。

#include "plugins/plugin_components.hpp"
#include "plugins/plugin_manifest.hpp"
#include "plugins/plugin_settings.hpp"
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
    nlohmann::json options = nlohmann::json::object(); // 已补齐默认值,不含敏感选项
    // 敏感选项的值(只在插件快照里读出,load_plugin_at 不读)。只给子进程环境变量、执行时的
    // 钩子命令替换与 MCP 配置用;报告、技能 / 命令正文、通道卡片名称都只看 options。
    nlohmann::json secret_options = nlohmann::json::object();
    bool dev = false;          // 来自 --plugin-dir,只在本次进程里生效
    InstalledPlugin record;    // dev 插件为空
    PluginScope enabled_source = PluginScope::User; // 由哪一层决定启用
};

struct PluginCatalog {
    std::string data_dir;
    std::string project_root;          // 空 = 只看全局层
    std::vector<LoadedPlugin> plugins; // 只含已启用的插件

    const LoadedPlugin* find(const std::string& name) const;
};

// 读一次磁盘,组出已启用插件。cwd 非空时按工作区分层(项目 / 本机设置)计算启用;
// dev_dirs 里的目录直接当作已启用插件加载,名字和已安装插件冲突时以 dev 为准。
PluginCatalog load_plugin_catalog(const std::string& data_dir,
                                  const std::vector<std::string>& dev_dirs = {},
                                  const std::string& cwd = {});

// 加载单个插件(不看是否启用),供详情、校验、安装预览使用。
std::optional<LoadedPlugin> load_plugin_at(const std::string& data_dir,
                                           const std::filesystem::path& root,
                                           const InstalledPlugin* record,
                                           std::vector<ManifestDiagnostic>* diagnostics = nullptr);

// ${ACECODE_PLUGIN_ROOT} / ${CLAUDE_PLUGIN_ROOT} / ${PLUGIN_ROOT} / *_DATA /
// ${user_config.KEY} 的替换。路径一律用正斜杠(和 Claude Code 在 Windows 上一致)。
// skill_dir 非空时同时替换 ${CLAUDE_SKILL_DIR}。
// 敏感选项只在 include_secrets 为真时替换:只有 MCP 配置的 env / headers 传真。技能 / 命令正文
// 会进模型上下文,命令行与参数会出现在进程列表和日志里,都不替换;子进程从环境变量读敏感值。
std::string substitute_plugin_variables(const std::string& text,
                                        const LoadedPlugin& plugin,
                                        const std::filesystem::path& skill_dir = {},
                                        bool include_secrets = false);
std::map<std::string, std::string> plugin_text_substitutions(
    const LoadedPlugin& plugin,
    const std::filesystem::path& skill_dir = {},
    bool include_secrets = false);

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
    // 不带 cwd 的读取按这个目录分层。TUI / headless 只服务一个工作区,填当前目录;
    // daemon 服务多个工作区,留空(全局层),各会话再按自己的目录分层。
    std::string default_cwd;
};

void enable_process_plugin_catalog(ProcessPluginCatalogOptions options);
void disable_process_plugin_catalog();
bool process_plugin_catalog_enabled();
// 安装记录变化后(安装 / 卸载 / 启停 / 改选项)调用,下次读取立即重建。
void invalidate_process_plugin_catalog();
// 未开启时返回空指针。按安装记录与工作区设置文件的修改时间自动刷新,dev 目录最多每
// 2 秒重扫一次。cwd 为空 = 只看全局层(MCP 全局作用域、daemon 共用的技能注册表用它)。
std::shared_ptr<const PluginCatalog> process_plugin_catalog(const std::string& cwd = {});
// 全局层里应当接入 MCP 运行时的服务器(已按 mcp_allow 过滤)。
nlohmann::json process_plugin_mcp_servers();

// 某个工作区相对全局层的 MCP 差异:added = 只在这个工作区启用的插件服务器(按项目级
// 服务器接入),removed = 全局启用、这个工作区停用的服务器 id(从会话白名单里去掉)。
struct WorkspacePluginMcpDelta {
    nlohmann::json added = nlohmann::json::object();
    std::set<std::string> removed;
};
WorkspacePluginMcpDelta workspace_plugin_mcp_delta(const std::string& cwd);

class ScopedProcessPluginCatalog {
public:
    explicit ScopedProcessPluginCatalog(ProcessPluginCatalogOptions options);
    ~ScopedProcessPluginCatalog();
    ScopedProcessPluginCatalog(const ScopedProcessPluginCatalog&) = delete;
    ScopedProcessPluginCatalog& operator=(const ScopedProcessPluginCatalog&) = delete;
};

} // namespace acecode::plugins

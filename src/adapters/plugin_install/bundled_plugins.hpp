#pragma once

// 随程序发布的示例插件(share/acecode/seed/plugins/<名字>/)。
//
// 启动时:没装过、也没被用户卸载过的就装上;来源是 bundled 且版本变了的就升级
// (保留启用状态和选项)。用户卸载后记进 dismissed_bundled,不再装回。

#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace acecode::plugins {

std::optional<std::filesystem::path> find_bundled_plugins_dir(const std::string& argv0_dir);

struct BundledReconcileResult {
    std::vector<std::string> installed;
    std::vector<std::string> updated;
    std::vector<std::string> errors;
};

BundledReconcileResult reconcile_bundled_plugins(const std::string& data_dir,
                                                 const std::filesystem::path& bundled_dir);

// 启动入口:找到随包目录并同步到当前数据目录,失败只记日志。
void reconcile_bundled_plugins_on_startup(const std::string& argv0_dir);

struct ProcessPluginStartup {
    std::string argv0_dir;
    bool reconcile_bundled = true;
    std::vector<std::string> dev_dirs;
    // nullopt = 插件 MCP 全部可用;有值时只放行这些服务器(headless 的 --enable-mcp)。
    std::optional<std::set<std::string>> mcp_allow;
    // TUI / headless 填当前目录(按它分层);daemon 留空。
    std::string cwd;
};

// daemon / TUI / headless 三个入口各调一次:同步预装插件(可选),再开启进程级插件快照。
void initialize_process_plugins(const ProcessPluginStartup& startup);

} // namespace acecode::plugins

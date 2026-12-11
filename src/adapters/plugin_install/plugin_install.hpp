#pragma once

// 插件的安装、卸载、预览与钩子信任。
//
// 安装 = 把插件目录(或 zip 解出来的目录)复制到
// <data_dir>/plugins/cache/<名字>/<版本>-<随机后缀>/,再写安装记录。每次安装都用
// 新目录:Windows 上正在运行的程序不能被覆盖,旧目录等没人用时再清理。
// 插件数据目录 <data_dir>/plugins/data/<名字>/ 在升级和卸载时都保留(卸载加 purge 才删)。

#include "plugins/plugin_store.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace acecode::plugins {

struct InstallRequest {
    std::string source_type = "local"; // local | zip | claude | bundled
    std::string source_ref;
    // nullopt:新装默认启用,覆盖安装保留原来的启用状态。
    std::optional<bool> enabled;
};

struct InstallOutcome {
    bool ok = false;
    std::string error;
    InstalledPlugin record;
    bool updated = false;
    nlohmann::json report = nlohmann::json::object();
};

InstallOutcome install_plugin_from_directory(const std::string& data_dir,
                                             const std::filesystem::path& source_dir,
                                             const InstallRequest& request);

// 目录或 .zip。expected_sha256 非空时先核对 zip 的 SHA-256。
InstallOutcome install_plugin_from_path(const std::string& data_dir,
                                        const std::filesystem::path& source,
                                        const InstallRequest& request,
                                        const std::string& expected_sha256 = {});

struct InspectOutcome {
    bool ok = false;
    std::string error;
    nlohmann::json report = nlohmann::json::object();
    nlohmann::json diagnostics = nlohmann::json::array();
};

// 只预览不安装:组件清单、会运行的程序、兼容性报告。
InspectOutcome inspect_plugin_source(const std::string& data_dir,
                                     const std::filesystem::path& source);

bool uninstall_plugin(const std::string& data_dir,
                      const std::string& name,
                      bool purge_data,
                      std::string* error = nullptr);

// 所有已安装插件(含停用的)的报告,附 enabled / source / installed_at。cwd 非空时
// enabled 是该工作区的实际状态,另附 userEnabled / projectEnabled / localEnabled /
// enabledSource(各层的值,未设置为 null)。进程级插件快照开启时,hooks.pending 是该插件
// 还没被信任的钩子命令条数(页面据此在安装后弹信任确认)。
nlohmann::json list_installed_plugin_reports(const std::string& data_dir,
                                             const std::string& cwd = {});
std::optional<nlohmann::json> installed_plugin_report(const std::string& data_dir,
                                                      const std::string& name,
                                                      const std::string& cwd = {});
// 工作区设置文件的位置,以及设置里启用了、但本机没安装的插件名。cwd 不是工作区时返回 null。
nlohmann::json workspace_plugin_settings_report(const std::string& data_dir,
                                                const std::string& cwd);

// 把某个插件当前的钩子定义记为已信任(用户在安装确认里看过命令之后调用)。
// 需要进程级插件快照已开启。返回新信任的条数。
int trust_installed_plugin_hooks(const std::string& plugin_name,
                                 std::string* error = nullptr);
// 各插件还没被信任的钩子命令条数(只含大于 0 的)。停用的插件不在其中:它的钩子不加载。
std::map<std::string, int> pending_plugin_hook_counts();

// 清掉 cache 里不再被安装记录引用、且超过 10 分钟没动过的旧版本目录。
void remove_orphaned_plugin_versions(const std::string& data_dir);

} // namespace acecode::plugins

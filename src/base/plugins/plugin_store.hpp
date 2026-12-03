#pragma once

// 插件安装记录:<data_dir>/plugins/installed.json。
//
// 插件的安装副本放在 <data_dir>/plugins/cache/<名字>/<版本>/,只读;插件自己的
// 数据放在 <data_dir>/plugins/data/<名字>/,升级时保留。记录文件的读写全部走
// state_file 的跨进程锁事务(桌面版会同时启动多个 daemon)。

#include "plugins/plugin_manifest.hpp"

#include <nlohmann/json.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace acecode::plugins {

struct InstalledPlugin {
    std::string name;
    std::string version;
    std::string install_path;   // UTF-8 绝对路径
    bool enabled = true;
    nlohmann::json options = nlohmann::json::object();
    std::string source_type;    // local | zip | claude | bundled | official(主题工坊官方目录)
    std::string source_ref;     // 来源路径或 Claude 的 name@marketplace
    std::string installed_at;
    std::string updated_at;
};

struct PluginStoreState {
    std::vector<InstalledPlugin> plugins;
    // 用户卸载过的预装插件,不再自动装回。
    std::vector<std::string> dismissed_bundled;
};

std::string plugins_home_dir(const std::string& data_dir);
std::string plugin_registry_path(const std::string& data_dir);
std::string plugin_cache_root(const std::string& data_dir);
std::string plugin_data_dir(const std::string& data_dir, const std::string& name);

PluginStoreState read_plugin_store(const std::string& data_dir);
std::optional<InstalledPlugin> find_installed_plugin(const std::string& data_dir,
                                                     const std::string& name);

// 新增或整条替换一条记录(按 name)。
bool put_installed_plugin(const std::string& data_dir,
                          const InstalledPlugin& plugin,
                          std::string* error = nullptr);
bool set_plugin_enabled(const std::string& data_dir,
                        const std::string& name,
                        bool enabled,
                        std::string* error = nullptr);
// 整体替换选项值(调用方先用 validate_plugin_option_values 校验)。
bool set_plugin_options(const std::string& data_dir,
                        const std::string& name,
                        const nlohmann::json& options,
                        std::string* error = nullptr);
// 删除记录;dismiss_bundled 为真时把名字记进 dismissed_bundled。
bool erase_installed_plugin(const std::string& data_dir,
                            const std::string& name,
                            bool dismiss_bundled,
                            std::string* error = nullptr);

// 选项:按说明文件补齐默认值。敏感选项一律不存、不返回。
nlohmann::json effective_plugin_options(const PluginManifest& manifest,
                                        const nlohmann::json& stored);
// 校验一组新值(只允许声明过的 key,类型与范围要对)。返回规整后的值。
std::optional<nlohmann::json> validate_plugin_option_values(
    const PluginManifest& manifest,
    const nlohmann::json& values,
    std::string* error = nullptr);

nlohmann::json installed_plugin_to_json(const InstalledPlugin& plugin);
InstalledPlugin installed_plugin_from_json(const std::string& name,
                                           const nlohmann::json& value);

} // namespace acecode::plugins

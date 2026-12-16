#pragma once

// 插件安装记录:<data_dir>/plugins/installed.json。
//
// 插件的安装副本放在 <data_dir>/plugins/cache/<名字>/<版本>/,只读;插件自己的
// 数据放在 <data_dir>/plugins/data/<名字>/,升级时保留。记录文件的读写全部走
// state_file 的跨进程锁事务(桌面版会同时启动多个 daemon)。

#include "plugins/plugin_manifest.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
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
    // 敏感选项:哪些键在凭据库里有值(值本身不在这里,见 plugin_secret_store.hpp)。
    std::vector<std::string> secret_keys;
    // 选项真正变化一次加一(含敏感值);daemon 据此广播 plugin_options_changed。
    std::int64_t options_revision = 0;
    // 最近一次变化涉及的键(敏感键只有名字):广播 plugin_options_changed 用。
    std::vector<std::string> options_changed;
    // 用户确认过的 command 动作:动作 id -> 定义的 SHA-256(定义变了要重新确认)。
    nlohmann::json trusted_actions = nlohmann::json::object();
};

struct PluginStoreState {
    std::vector<InstalledPlugin> plugins;
    // 用户卸载过的预装插件,不再自动装回。
    std::vector<std::string> dismissed_bundled;
    // 凭据条目名前缀(见 plugin_secret_store_id);还没存过敏感值时为空。
    std::string secret_store_id;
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
// 读-改-写一条已有记录(跨进程加锁)。mutate 返回 false 表示不写;记录不存在时返回 false。
bool update_installed_plugin(const std::string& data_dir,
                             const std::string& name,
                             const std::function<bool(InstalledPlugin&)>& mutate,
                             std::string* error = nullptr);
// 安装记录顶层的 store_id:区分不同数据目录的凭据条目。create 为真且还没有时生成并写入;
// 读不到或写不进时返回空串。
std::string plugin_secret_store_id(const std::string& data_dir, bool create);

// 删除记录;dismiss_bundled 为真时把名字记进 dismissed_bundled。
bool erase_installed_plugin(const std::string& data_dir,
                            const std::string& name,
                            bool dismiss_bundled,
                            std::string* error = nullptr);

// 选项:按说明文件补齐默认值。敏感选项不在这里(值在凭据库,见 plugin_options.hpp)。
nlohmann::json effective_plugin_options(const PluginManifest& manifest,
                                        const nlohmann::json& stored);
// 校验一组新值(只允许声明过的 key,类型与范围要对)。返回规整后的值。
// 敏感选项接受字符串或 null(null 规整成空串 = 清除),最长 kMaxSensitiveOptionBytes。
std::optional<nlohmann::json> validate_plugin_option_values(
    const PluginManifest& manifest,
    const nlohmann::json& values,
    std::string* error = nullptr);

nlohmann::json installed_plugin_to_json(const InstalledPlugin& plugin);
InstalledPlugin installed_plugin_from_json(const std::string& name,
                                           const nlohmann::json& value);

} // namespace acecode::plugins

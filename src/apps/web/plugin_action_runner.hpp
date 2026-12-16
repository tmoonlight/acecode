#pragma once

// 插件设置页的 command 动作:运行插件里的程序(openspec add-plugin-settings-actions D3)。
//
// 标准输入一行 JSON({"action", "args", "run_id"})后关闭;标准输出每行一个 JSON 事件:
//   {"event":"set_options","options":{...}}   写插件选项(只能写本插件声明过的键)
//   {"event":"open_url","url":"https://..."}  请发起的页面在外部浏览器打开
//   {"event":"notify","text":"...","level":"info|ok|error"}
//   {"event":"result","ok":true,"message":"...","data":{...}}
// 其它行忽略,标准错误丢弃。一次性运行有超时;常驻(resident)不限时,同一个动作只留一个实例,
// 再启动先结束旧的,插件停用 / 卸载、daemon 退出时结束。事件经 hooks.publish 推给本机页面。

#include "plugins/plugin_catalog.hpp"

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace acecode::web {

struct PluginActionHooks {
    // 推给本机页面的 plugin_action 事件载荷(带 plugin / action / runId / type)。
    std::function<void(const nlohmann::json& payload)> publish;
    // 插件程序交还的选项真的写进去之后调用(选项广播与运行时刷新)。
    std::function<void(const std::string& plugin)> options_written;
};

// 一行标准输出是不是插件程序的事件。是就返回规整、限长后的事件({"event", ...});否则 nullopt。
std::optional<nlohmann::json> parse_plugin_action_event(const std::string& line);

// 动作要运行的 argv:Windows 上有 commandWindows 就用它,别处用 command;路径必须在插件内且存在。
// 参数里的插件变量照常替换(不含敏感选项)。不合格时返回空并写原因。
std::vector<std::string> plugin_action_argv(const plugins::LoadedPlugin& plugin,
                                            const plugins::SettingsActionSpec& action,
                                            std::string* error);

class PluginActionRunner {
public:
    PluginActionRunner(std::string data_dir, PluginActionHooks hooks);
    ~PluginActionRunner();
    PluginActionRunner(const PluginActionRunner&) = delete;
    PluginActionRunner& operator=(const PluginActionRunner&) = delete;

    // 启动一次运行。同一个动作还在运行时先结束旧的(等它退出)再启动。
    bool start(const plugins::LoadedPlugin& plugin,
               const plugins::SettingsActionSpec& action,
               const std::string& run_id,
               const nlohmann::json& args,
               std::string* error);
    // 结束某个动作的运行;没有在运行的返回 false。
    bool stop(const std::string& plugin, const std::string& action);
    // 插件停用 / 卸载:结束它的全部运行。
    void stop_plugin(const std::string& plugin);
    // daemon 退出:结束全部运行,之后不再接受启动。
    void stop_all();
    // 这个插件正在运行的动作 id。
    std::vector<std::string> running(const std::string& plugin) const;

    struct Shared;

private:
    std::shared_ptr<Shared> shared_;
};

} // namespace acecode::web

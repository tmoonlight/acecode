#pragma once

// 插件选项变更广播(openspec add-plugin-settings-actions D7)。
//
// 改选项的路有设置页、命令行、另一个 daemon、消息通道连接程序与插件程序,只有第一条经过本 daemon
// 的接口,所以由这里每秒核对一次安装记录(修改时间与大小没变时不读文件),发现某个插件的选项
// revision / 值变了,先让运行时跟上(MCP 配置、消息通道),再推 plugin_options_changed:
// {plugin, revision, changed, options}。
// options 是报告里的选项列表,敏感项只有 hasValue。第一次核对只建基线。

#include "plugins/plugin_store.hpp"
#include "utils/joining_thread.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace acecode::web {

struct PluginOptionState {
    std::int64_t revision = 0;
    nlohmann::json options = nlohmann::json::object();
    std::vector<std::string> secret_keys;
    std::vector<std::string> last_changed;
};

std::map<std::string, PluginOptionState> plugin_option_states(const plugins::PluginStoreState& store);

// 两次核对之间选项变了的插件,以及变了的键。revision 前进一步时用记录里的 options_changed;
// 手改文件(revision 没动)或跳了几步时比较明文值与敏感键名,再并上 options_changed。
// 新装、卸载的插件不算(安装接口自己会刷新页面)。
std::map<std::string, std::vector<std::string>> changed_plugin_options(
    const std::map<std::string, PluginOptionState>& before,
    const std::map<std::string, PluginOptionState>& after);

class PluginOptionsWatch {
public:
    using Publish = std::function<void(const nlohmann::json& payload)>;
    // refresh:发现有插件的选项变了时先调一次(钩子注册表、MCP 运行时、消息通道跟上),再逐个推送。
    PluginOptionsWatch(std::string data_dir, Publish publish, std::function<void()> refresh = {});
    ~PluginOptionsWatch();
    PluginOptionsWatch(const PluginOptionsWatch&) = delete;
    PluginOptionsWatch& operator=(const PluginOptionsWatch&) = delete;

    void start();
    void stop();
    // 立刻核对一次(本 daemon 写了选项之后调用,不等下一秒)。
    void check_now();

    struct Shared;

private:
    std::shared_ptr<Shared> shared_;
    JoiningThread thread_;
};

} // namespace acecode::web

#pragma once

// 插件变化(安装 / 卸载 / 启停 / 改选项)之后,让本 daemon 的钩子注册表、MCP 运行时与
// 消息通道跟上。设置页接口与会话里的 install_plugin 工具共用这一份。技能与命令每次读取都看
// 插件快照,不需要这里处理。
//
// 可以在回合内的工具线程上调用:工具执行时已释放工具表的锁;会话策略刷新对正在跑
// 回合的会话只排队,不等待。

#include <functional>
#include <shared_mutex>
#include <string>

namespace acecode {
class HookManager;
class McpManager;
class ToolExecutor;
class SessionRegistry;
struct AppConfig;
}

namespace acecode::web {

struct PluginRuntimeTargets {
    HookManager* hook_manager = nullptr;
    McpManager* mcp_manager = nullptr;
    ToolExecutor* tools = nullptr;
    SessionRegistry* session_registry = nullptr;
    const AppConfig* app_config = nullptr;
    std::shared_mutex* app_config_mutex = nullptr;
    std::string cwd; // daemon 的启动目录:钩子注册表按它加载项目来源
    // 插件自带的消息通道:按最新的插件状态增删平台、换用新选项。没有通道宿主时为空。
    std::function<void()> sync_channels;
};

void refresh_plugin_runtime(const PluginRuntimeTargets& targets);

} // namespace acecode::web

#pragma once

// 会话里的插件工具:inspect_plugin(只读检查一个插件文件夹)与 install_plugin(把插件
// 装进正在运行的 ACECode)。两者都要先加载 plugin-creator 技能才出现在工具表里。
//
// 为什么不用 `acecode plugin ...` 命令行:bash 里 PATH 上的 acecode 不一定是正在
// 运行的这一个(开发机常有旧版本在前面,用户机器上可能根本不在 PATH 里),装进的
// 数据目录与版本都可能对不上。工具由当前进程执行,装完立即生效。

#include "tool/tool_executor.hpp"

#include <functional>
#include <string>

namespace acecode::plugins {

struct PluginToolOptions {
    // 空 = 每次调用时取 get_acecode_dir();测试注入临时目录。
    std::string data_dir;
    // 装上带钩子或 MCP 服务器的插件后调用,让本进程的钩子注册表与 MCP 运行时跟上。
    // 技能与命令每次读取都看插件快照,不需要它。
    std::function<void()> after_change;
};

ToolImpl create_inspect_plugin_tool(PluginToolOptions options = {});
ToolImpl create_install_plugin_tool(PluginToolOptions options = {});

} // namespace acecode::plugins

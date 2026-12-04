#pragma once

#include "command_registry.hpp"

namespace acecode {

// /plugins:列出、查看、启停插件。安装、卸载、导入走 `acecode plugin` 命令行或桌面版设置页。
void register_plugins_command(CommandRegistry& registry);

} // namespace acecode

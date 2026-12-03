#pragma once

// acecode plugin <command> —— 插件的命令行管理。

#include <iosfwd>
#include <string>
#include <vector>

namespace acecode::plugins_cli {

std::string command_help();
// data_dir 为空时用当前数据目录(get_acecode_dir)。返回进程退出码,用法错误返回 64。
int run_cli(const std::vector<std::string>& arguments,
            std::ostream& out,
            std::ostream& error,
            const std::string& data_dir = {});

} // namespace acecode::plugins_cli

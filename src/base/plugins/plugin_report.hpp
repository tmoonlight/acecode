#pragma once

// 插件的组件清单与兼容性报告。校验(validate)、安装预览、导入、设置页详情、
// CLI 与 TUI 共用这一份 JSON,保证各处说的是同一件事。
//
// compat 分四类,每项是 {"code", "detail"}:
//   ok         原样可用
//   converted  ACECode 自动转换后可用(Claude 写法的 MCP、${CLAUDE_PLUGIN_ROOT} 等)
//   ignored    ACECode 不支持,已忽略(输出风格、LSP、prompt 型钩子 ...)
//   needs_fix  需要插件作者修改(只能在 POSIX shell 里运行的钩子命令 ...)

#include "plugins/plugin_catalog.hpp"

#include <nlohmann/json.hpp>

namespace acecode::plugins {

nlohmann::json build_plugin_report(const LoadedPlugin& plugin);

nlohmann::json manifest_diagnostics_to_json(const std::vector<ManifestDiagnostic>& diagnostics);

// 一份钩子命令是否只能在 POSIX shell 里跑(Windows 上会失败)。
bool hook_command_looks_posix_only(const std::string& command);

// ACECode 会派发的钩子事件。
bool is_dispatched_hook_event(const std::string& event);

// CLI 与 TUI 共用的文字版报告(英文,与其它 CLI 输出一致)。
std::string format_plugin_report_text(const nlohmann::json& report);
std::string format_plugin_list_text(const nlohmann::json& reports);

} // namespace acecode::plugins

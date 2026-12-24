#pragma once

#include "platform/native_ui/open_in_explorer.hpp"

#include <filesystem>
#include <optional>
#include <string>

// open_in_explorer.cpp 与各平台实现之间的内部接口,外部只用 open_in_explorer.hpp。
namespace acecode::desktop::detail {

// 命令发出去了,但资源管理器没有弹出任何窗口。
inline constexpr const char* kNoFileManagerWindow = "file manager window did not appear";

// 请系统文件管理器打开目录 / 选中文件。path 必须是存在的绝对路径。
bool launch_file_manager(const std::filesystem::path& path,
                         OpenInExplorerTargetKind kind,
                         std::string& error);

// 系统文件管理器能不能直接接受这么长的路径(Windows 的 Shell 接口只到 259 个字符)。
bool file_manager_accepts_length(const std::filesystem::path& path);

// 超长路径换成 8.3 短名后放得下时返回它;卷上关了短名、或者仍放不下时返回空。
std::optional<std::filesystem::path> short_form_for_file_manager(
    const std::filesystem::path& path);

} // namespace acecode::desktop::detail

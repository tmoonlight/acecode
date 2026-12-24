#pragma once

#include "platform/native_ui/open_in_explorer.hpp"

#include <filesystem>
#include <string>

namespace acecode::tui {

struct TuiChatFileLinkResult {
    // false means this href is not a local filesystem link and the caller
    // should preserve the existing mouse-event path.
    bool handled = false;
    bool ok = false;
    // ok=false 但不为空时是「找过、但不存在」的位置,打开时退到它最近的上级文件夹。
    std::filesystem::path path;
    std::string error;
    // 打开的是上级文件夹,不是链接指的位置。
    bool opened_parent = false;
};

TuiChatFileLinkResult resolve_tui_chat_file_link(
    const std::string& href,
    const std::string& cwd_utf8);

TuiChatFileLinkResult open_tui_chat_file_link(
    const std::string& href,
    const std::string& cwd_utf8,
    acecode::desktop::OpenInExplorerLauncher launcher = {});

} // namespace acecode::tui

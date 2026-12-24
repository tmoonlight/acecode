#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace acecode::desktop {

// 打开的不是请求的位置本身,而是离它最近的上级文件夹时的原因。
enum class OpenInExplorerFallback {
    None,
    Missing,      // 原位置已经不存在(删除 / 移动 / 改名)
    Unsupported,  // 位置还在,但没有权限或路径太长,系统文件管理器到不了
};

struct OpenInExplorerResult {
    bool ok = false;
    std::string error;  // 英文,给日志;界面按 code 选文案
    // 失败原因的稳定代号:invalid_path / not_found / unavailable / timeout /
    // no_window / launch_failed。成功时为空。
    std::string code;
    std::string opened_path;
    OpenInExplorerFallback fallback = OpenInExplorerFallback::None;
};

enum class OpenInExplorerTargetKind {
    Directory,
    File,
};

// 一次「打开文件夹」真正要打开的位置,见 resolve_open_in_explorer_target。
struct OpenInExplorerTarget {
    bool ok = false;
    std::filesystem::path path;
    OpenInExplorerTargetKind kind = OpenInExplorerTargetKind::Directory;
    OpenInExplorerFallback fallback = OpenInExplorerFallback::None;
    std::string code;
    std::string error;
};

using OpenInExplorerLauncher = std::function<bool(
    const std::filesystem::path&,
    OpenInExplorerTargetKind,
    std::string&)>;

enum class FileManagerWindowAction {
    None,
    Raise,
};

// 资源管理器窗口出现后,要不要由我们把它拉到前台。窗口句柄用整数表示(0 = 没有)。
// foreground_before: 发起打开时的前台窗口;foreground_now: 窗口出现后的前台窗口;
// opened_window: 显示目标文件夹的资源管理器窗口。前台仍停在发起方 = 新窗口被压在
// 后面,需要拉起;前台已是别的窗口 = 用户已经切走,不抢焦点。
FileManagerWindowAction decide_file_manager_window_action(
    std::uintptr_t foreground_before,
    std::uintptr_t foreground_now,
    std::uintptr_t opened_window);

// 把请求的路径换成能打开的位置。先整理写法(引号、file://、~、/c/… 与 /mnt/c/…、
// 末尾的 :行号),目标还在就用它;不在、没权限或路径太长时往上找最近的、还在的文件夹。
// 不会一路退到盘符根目录(请求的位置本来就在根目录下时除外)。
OpenInExplorerTarget resolve_open_in_explorer_target(
    const std::string& path_utf8);

// 所有「打开文件夹 / 在资源管理器中显示」的唯一入口(桌面 bridge、REST、TUI)。
// Windows 会等资源管理器窗口真的出现才算成功(通常 0.3–0.6 秒),没出现就再试一次;
// 磁盘或网络位置没有响应时 15 秒后返回 timeout。失败和退到上级文件夹都写日志。
OpenInExplorerResult open_path_in_file_manager(
    const std::string& path_utf8,
    OpenInExplorerLauncher launcher = {});

// bridge 与 REST 共用的回复正文:{ok:true, path, fallback?} / {ok:false, code, error}。
std::string open_in_explorer_response_json(const OpenInExplorerResult& result);

} // namespace acecode::desktop

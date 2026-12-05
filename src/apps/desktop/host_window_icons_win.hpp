#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace acecode::desktop::detail {

// exe 资源里的一个图标,大小两档各取一份,直到进程退出;只在 GUI 线程使用。
struct HostWindowIcons {
    explicit HostWindowIcons(int resource_id);
    ~HostWindowIcons();
    HostWindowIcons(const HostWindowIcons&) = delete;
    HostWindowIcons& operator=(const HostWindowIcons&) = delete;

    HICON large_icon = nullptr;
    HICON small_icon = nullptr;
};

// 应用图标(acecode.ico,资源 1):主窗口与它的窗口类。
const HostWindowIcons& host_window_icons();
// 会话图标(acecode_session.ico,资源 2):拉出成独立窗口的详情面板。资源缺失时
// 退回应用图标。
const HostWindowIcons& session_window_icons();

// 给已创建的窗口设标题栏 / 任务栏图标(窗口类没带图标时用)。
void apply_host_window_icons(HWND hwnd);

} // namespace acecode::desktop::detail
#endif

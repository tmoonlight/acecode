#pragma once

#include "window_size.hpp"

#include <optional>

namespace acecode::desktop {

// state.json 的 desktop_panel_window 段:上次关闭面板窗口时的位置和尺寸,所有面板
// 窗口共用一份(面板 id 每次拉出都不同)。格式与校验同 desktop_window
// (window_bounds_state.hpp):坏数据读成空值,永不抛异常。
std::optional<SavedDesktopWindowBounds> read_panel_window_bounds();
// 原子写,保留其他 key;失败只记日志。
void write_panel_window_bounds(const SavedDesktopWindowBounds& bounds);

} // namespace acecode::desktop

#pragma once

#include "platform/native_ui/folder_picker.hpp"
#include "window_size.hpp"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace acecode::desktop {

// Normalize the Linux process identity to the installed desktop entry before
// the first GTK window exists. Wayland derives the toplevel application id from
// the program name, and GTK derives the X11 WM_CLASS from the same name at
// initialization, so compositors can resolve the taskbar icon from
// acecode.desktop.
void configure_linux_application_identity();
// Apply the window icon where the platform still supports one, and fall back
// to the theme icon named by the same id.
void apply_linux_window_identity(void* window);

// GTK uses logical coordinates for both monitor work areas and window sizes.
WindowRect linux_active_work_area();
// 返回摆放的目标矩形(请求值,窗口管理器可能稍后才生效)。
WindowRect center_linux_window(void* window, WindowRect work_area);
// 全部显示器的工作区。
std::vector<DesktopWindowMonitor> linux_monitor_work_areas();
// 把窗口放到指定位置并设成指定大小(Wayland 上位置由合成器决定)。
void place_linux_window(void* window, WindowRect rect);

// 记录一个顶层窗口普通状态的位置和尺寸(GtkWindow*),窗口销毁之后仍读得到最后的值。
class LinuxWindowBoundsTracker {
public:
    LinuxWindowBoundsTracker();
    ~LinuxWindowBoundsTracker();
    LinuxWindowBoundsTracker(const LinuxWindowBoundsTracker&) = delete;
    LinuxWindowBoundsTracker& operator=(const LinuxWindowBoundsTracker&) = delete;

    // placed 是刚请求的摆放位置:最大化期间不更新普通状态,先用它填上,否则一直最大化到
    // 关窗时什么也记不下。
    void start(void* window, WindowRect placed, bool maximized);
    // start 之前为空。
    std::optional<SavedDesktopWindowBounds> bounds() const;

private:
    struct Memory;
    std::unique_ptr<Memory> memory_;
};

// 主窗口首次显示:有保存值就按保存值摆放(X11 完整可见时原位恢复,Wayland 只恢复
// 尺寸并居中),否则照旧居中;之后开始记录普通状态的位置和尺寸。
void place_linux_window_on_first_show(void* window,
                                      const std::optional<SavedDesktopWindowBounds>& saved);
// 启动期间藏住主窗口,直到首次显示(首次显示时要把透明度设回 1)。
void conceal_linux_startup_window(void* window);
// 最后一次记下的主窗口;首次显示之前为空。
std::optional<SavedDesktopWindowBounds> linux_window_bounds();
FolderPickOutcome pick_linux_folder(void* parent);
void configure_linux_native_services(void* webview_widget);
// Origin of the page native code navigated to; only it may use the microphone.
void set_linux_trusted_page_origin(void* webview_widget, const std::string& origin);

} // namespace acecode::desktop

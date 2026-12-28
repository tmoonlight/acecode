#pragma once

// Linux 启动浮窗的几何与像素计算(纯函数,无平台依赖,单测见
// tests/desktop/splash_window_geometry_test.cpp)。尺寸口径与 Windows 的 splash_screen.cpp 相同。

#include <cstdint>
#include <string>
#include <vector>

namespace acecode::desktop {

struct SplashLayout {
    int window_width = 0;
    int window_height = 0;
    int icon_size = 0;
    int icon_top = 0;
    int status_top = 0;
};

// area_* 是显示器工作区的逻辑尺寸;scale 是逻辑到像素的倍数。返回像素。
SplashLayout splash_layout(int area_width, int area_height, double scale);

struct SplashSpan {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    friend bool operator==(const SplashSpan& a, const SplashSpan& b) {
        return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    }
};

// 没有合成器时窗口不能半透明,只能按形状裁切:列出不透明度过半的像素段(预乘 BGRA)。
// 上下两行段相同就并成一块。
std::vector<SplashSpan> splash_opaque_spans(const std::vector<std::uint32_t>& pixels, int width);

// 两帧之间有变化的行 [first, last);没有变化时 first == last。
struct SplashRows {
    int first = 0;
    int last = 0;
};
SplashRows splash_changed_rows(const std::vector<std::uint32_t>& before,
                               const std::vector<std::uint32_t>& after, int width);

// X 资源串(根窗口的 RESOURCE_MANAGER)里的 Xft.dpi 换算成缩放倍数;没有或不合理时返回 1。
double splash_scale_from_x_resources(const std::string& resources);

}  // namespace acecode::desktop

#pragma once

#include "splash_animation.hpp"

#include <cstdint>

// 只在编桌面壳的 Linux 构建里有(cmake/acecode_layer_libraries.cmake 找到 cairo 后定义)。
#ifdef ACECODE_SPLASH_CAIRO

namespace acecode::desktop {

// 与 splash_icon_painter_win.hpp 同一约定:把一帧启动图标画进 32 位预乘 BGRA 缓冲
// (行距 width*4,自上而下),叠加在已有内容之上。origin_x / origin_y / size 是 512 视口在
// 缓冲里的位置与边长(像素)。可以在任意线程调用。
bool paint_splash_icon(std::uint32_t* pixels,
                       int width,
                       int height,
                       double origin_x,
                       double origin_y,
                       double size,
                       const splash_anim::Frame& frame);

}  // namespace acecode::desktop

#endif

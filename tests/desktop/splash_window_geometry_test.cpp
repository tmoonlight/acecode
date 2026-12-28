// Linux 启动浮窗的尺寸、裁切形状、增量重绘与缩放换算。

#include "desktop/splash_window_geometry.hpp"

#include <gtest/gtest.h>

using namespace acecode::desktop;

namespace {

constexpr std::uint32_t kSolid = 0xFF2563EBu;
constexpr std::uint32_t kFaint = 0x40000000u;  // 四分之一不透明

}  // namespace

// 场景:普通显示器、4K 200% 缩放、竖屏小屏。
// 期望:图标取短边的六分之一并限制在 160~256;放大两倍时整体等比放大;窗口不宽过屏幕。
TEST(SplashWindowGeometry, LayoutFollowsWorkAreaAndScale) {
    const auto normal = splash_layout(1920, 1040, 1.0);
    EXPECT_EQ(normal.icon_size, 173);
    EXPECT_EQ(normal.window_width, 520);
    EXPECT_EQ(normal.window_height, normal.icon_top + normal.icon_size + 64);
    EXPECT_EQ(normal.status_top, normal.icon_top + normal.icon_size + 8);

    const auto doubled = splash_layout(1920, 1040, 2.0);
    EXPECT_EQ(doubled.icon_size, normal.icon_size * 2);
    EXPECT_EQ(doubled.window_width, normal.window_width * 2);

    EXPECT_EQ(splash_layout(3840, 2160, 1.0).icon_size, 256);
    EXPECT_EQ(splash_layout(400, 300, 1.0).icon_size, 160);
    EXPECT_EQ(splash_layout(400, 300, 1.0).window_width, 368);
}

// 场景:没有合成器,窗口只能按形状裁切。
// 期望:只留不透明度过半的像素;同一行可以有几段;上下相同的行并成一块。
TEST(SplashWindowGeometry, OpaqueSpansCoverSolidPixelsOnly) {
    const std::vector<std::uint32_t> pixels{
        0, kSolid, kSolid, 0, kSolid,
        0, kSolid, kSolid, 0, kSolid,
        0, 0,      kSolid, kFaint, 0,
        0, 0,      0,      0, 0,
        0, 0,      kSolid, 0, 0,
    };
    const std::vector<SplashSpan> expected{
        {1, 0, 2, 2}, {4, 0, 1, 2}, {2, 2, 1, 1}, {2, 4, 1, 1}};
    EXPECT_EQ(splash_opaque_spans(pixels, 5), expected);
    EXPECT_TRUE(splash_opaque_spans(std::vector<std::uint32_t>(25, 0), 5).empty());
    EXPECT_TRUE(splash_opaque_spans({}, 0).empty());
}

// 场景:读取期间只有波浪在动,每帧只送有变化的行。
// 期望:给出变化行的范围;没变化时为空;没有上一帧(或内容丢失)时整幅重送。
TEST(SplashWindowGeometry, ChangedRowsLimitTheUpload) {
    const std::vector<std::uint32_t> before(4 * 6, kSolid);
    auto after = before;
    EXPECT_EQ(splash_changed_rows(before, after, 4).first,
              splash_changed_rows(before, after, 4).last);
    after[2 * 4 + 1] = kFaint;
    after[4 * 4 + 3] = kFaint;
    const auto rows = splash_changed_rows(before, after, 4);
    EXPECT_EQ(rows.first, 2);
    EXPECT_EQ(rows.last, 5);
    const auto all = splash_changed_rows({}, after, 4);
    EXPECT_EQ(all.first, 0);
    EXPECT_EQ(all.last, 6);
}

// 场景:Wayland 会话里浮窗走 XWayland,缩放从 X 资源的 Xft.dpi 取。
// 期望:192 是两倍;没写、写坏了、小于 96 或大得离谱都按原尺寸;不误认名字相近的资源。
TEST(SplashWindowGeometry, ScaleComesFromXResources) {
    EXPECT_DOUBLE_EQ(splash_scale_from_x_resources("Xcursor.size:\t24\nXft.dpi:\t192\n"), 2.0);
    EXPECT_DOUBLE_EQ(splash_scale_from_x_resources("Xft.dpi: 144"), 1.5);
    EXPECT_DOUBLE_EQ(splash_scale_from_x_resources(""), 1.0);
    EXPECT_DOUBLE_EQ(splash_scale_from_x_resources("Xft.dpi:\tauto\n"), 1.0);
    EXPECT_DOUBLE_EQ(splash_scale_from_x_resources("Xft.dpi:\t72\n"), 1.0);
    EXPECT_DOUBLE_EQ(splash_scale_from_x_resources("Xft.dpi:\t9600\n"), 1.0);
    EXPECT_DOUBLE_EQ(splash_scale_from_x_resources("Old.Xft.dpi:\t192\n"), 1.0);
}

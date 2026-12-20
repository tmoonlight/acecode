#include "desktop/taskbar_badge.hpp"

#ifdef _WIN32
#include "desktop/taskbar_badge_win.hpp"
#include "test_support/desktop/icon_pixels_win.hpp"
#include <algorithm>
#include <filesystem>
#endif

#include <gtest/gtest.h>

using namespace acecode::desktop;

#ifdef _WIN32
TEST(TaskbarBadge, PreservesOriginalArtworkOutsideUpperRightCorner) {
    const auto path = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path()
                    / "assets/windows/acecode.ico";
    using Icon = std::unique_ptr<std::remove_pointer_t<HICON>, decltype(&::DestroyIcon)>;
    using acecode::test_support::read_icon_pixels;
    for (const int size : {16, 20, 24, 32, 36, 40, 48, 64}) {
        SCOPED_TRACE(size);
        Icon original(static_cast<HICON>(::LoadImageW(nullptr, path.c_str(), IMAGE_ICON,
                                                      size, size, LR_LOADFROMFILE)), ::DestroyIcon);
        ASSERT_TRUE(original);
        std::vector<BYTE> before;
        ASSERT_NO_FATAL_FAILURE(read_icon_pixels(original.get(), size, before));
        for (const int count : {1, 32, 120}) {
            SCOPED_TRACE(count);
            const TaskbarBadge badge{count, {37, 99, 235}, {255, 255, 255}, {245, 245, 242}};
            Icon icon(create_taskbar_badged_icon(original.get(), size, badge), ::DestroyIcon);
            ASSERT_TRUE(icon);
            std::vector<BYTE> after;
            ASSERT_NO_FATAL_FAILURE(read_icon_pixels(icon.get(), size, after));
            EXPECT_NE(before, after);
            for (int y = 0; y < size; ++y) {
                const int offset = y * size * 4;
                const int width = y < size / 2 ? size / 2 : size;
                ASSERT_TRUE(std::equal(before.begin() + offset, before.begin() + offset + width * 4,
                                       after.begin() + offset)) << "row " << y;
            }
        }
    }
}
#endif

TEST(TaskbarBadge, FormatsUnreadBoundaries) {
    EXPECT_EQ(taskbar_badge_label(0), "");
    EXPECT_EQ(taskbar_badge_label(1), "1");
    EXPECT_EQ(taskbar_badge_label(32), "32");
    EXPECT_EQ(taskbar_badge_label(99), "99");
    EXPECT_EQ(taskbar_badge_label(100), "99+");
}

TEST(TaskbarBadge, ParsesThemeColorsAndAcceptsClearWithoutColors) {
    const auto badge = parse_taskbar_badge_args(
        R"([{"count":32,"background":"#7c3aed","foreground":"#ffffff","outline":"#f5f5f2"}])");
    ASSERT_TRUE(badge);
    EXPECT_EQ(badge->count, 32);
    EXPECT_EQ(badge->background, (WindowBackgroundColor{0x7c, 0x3a, 0xed}));
    EXPECT_EQ(badge->foreground, (WindowBackgroundColor{255, 255, 255}));
    const auto clear = parse_taskbar_badge_args(R"([{"count":0}])");
    ASSERT_TRUE(clear);
    EXPECT_EQ(clear->count, 0);
}

TEST(TaskbarBadge, RejectsMalformedCountsAndColors) {
    for (const auto* value : {"null", "{}", "[]", "[null]", "[{},{}]",
                             "[{\"count\":-1}]", "[{\"count\":true}]",
                             "[{\"count\":1.5}]", "[{\"count\":2147483648}]",
                             "[{\"count\":18446744073709551615}]",
                             "[{\"count\":1}]",
                             "[{\"count\":1,\"background\":123}]"}) {
        EXPECT_FALSE(parse_taskbar_badge_args(value)) << value;
    }
}

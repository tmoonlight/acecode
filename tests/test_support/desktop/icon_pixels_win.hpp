#pragma once

#include <windows.h>
#include <gtest/gtest.h>

#include <memory>
#include <type_traits>
#include <vector>

namespace acecode::test_support {

// Read a square HICON as top-down BGRA pixels, including its alpha channel.
inline void read_icon_pixels(HICON icon, int size, std::vector<BYTE>& pixels) {
    ICONINFO info{};
    ASSERT_TRUE(::GetIconInfo(icon, &info));
    using Bitmap = std::unique_ptr<std::remove_pointer_t<HBITMAP>, decltype(&::DeleteObject)>;
    Bitmap color(info.hbmColor, ::DeleteObject), mask(info.hbmMask, ::DeleteObject);
    BITMAP bitmap{};
    ASSERT_EQ(::GetObjectW(color.get(), sizeof(bitmap), &bitmap), sizeof(bitmap));
    ASSERT_EQ(bitmap.bmWidth, size);
    ASSERT_EQ(bitmap.bmHeight, size);

    BITMAPINFO format{};
    format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    format.bmiHeader.biWidth = size;
    format.bmiHeader.biHeight = -size;
    format.bmiHeader.biPlanes = 1;
    format.bmiHeader.biBitCount = 32;
    format.bmiHeader.biCompression = BI_RGB;
    std::unique_ptr<std::remove_pointer_t<HDC>, decltype(&::DeleteDC)> dc(
        ::CreateCompatibleDC(nullptr), ::DeleteDC);
    ASSERT_TRUE(dc);
    pixels.resize(size * size * 4);
    ASSERT_EQ(::GetDIBits(dc.get(), color.get(), 0, size, pixels.data(), &format, DIB_RGB_COLORS), size);
}

} // namespace acecode::test_support

#include "taskbar_badge_win.hpp"

#ifdef _WIN32
#include <commctrl.h>
#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <memory>
#include <type_traits>
#include <vector>

namespace acecode::desktop {
namespace {

struct BadgeGraphicsRuntime {
    ULONG_PTR token = 0;
    BadgeGraphicsRuntime() {
        Gdiplus::GdiplusStartupInput input;
        if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) token = 0;
    }
    ~BadgeGraphicsRuntime() {
        if (token) Gdiplus::GdiplusShutdown(token);
    }
};

Gdiplus::Color badge_color(WindowBackgroundColor color) {
    return Gdiplus::Color(255, color.r, color.g, color.b);
}

} // namespace

HICON create_taskbar_badged_icon(HICON original, int size, const TaskbarBadge& badge) {
    if (!original || size < 16 || size > 256 || badge.count <= 0) return nullptr;
    static BadgeGraphicsRuntime runtime;
    if (!runtime.token) return nullptr;

    // Copy the full frame in straight alpha. DrawIconEx would premultiply its
    // translucent edges before Windows blends the new HICON a second time.
    ICONINFO source{};
    if (!::GetIconInfo(original, &source)) return nullptr;
    using OwnedBitmap = std::unique_ptr<std::remove_pointer_t<HBITMAP>, decltype(&::DeleteObject)>;
    OwnedBitmap color(source.hbmColor, ::DeleteObject), mask(source.hbmMask, ::DeleteObject);
    if (!color) return nullptr;
    OwnedBitmap frame(static_cast<HBITMAP>(::CopyImage(
        color.get(), IMAGE_BITMAP, size, size, LR_CREATEDIBSECTION)), ::DeleteObject);
    BITMAP bits{};
    if (!frame || !::GetObjectW(frame.get(), sizeof(bits), &bits) ||
        !bits.bmBits || bits.bmBitsPixel != 32 ||
        bits.bmWidth != size || bits.bmHeight != size) return nullptr;

    // The DIB is bottom-up. Give GDI+ its top row and a negative stride.
    auto* top = static_cast<BYTE*>(bits.bmBits) + (size - 1) * bits.bmWidthBytes;
    {
        Gdiplus::Bitmap bitmap(size, size, -bits.bmWidthBytes, PixelFormat32bppARGB, top);
        Gdiplus::Graphics graphics(&bitmap);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        const float diameter = size * 0.5f;
        const float border = std::max(1.0f, diameter * 0.06f);
        Gdiplus::RectF circle(size - diameter, 0.0f, diameter, diameter);
        Gdiplus::SolidBrush outline(badge_color(badge.outline));
        Gdiplus::SolidBrush background(badge_color(badge.background));
        Gdiplus::SolidBrush foreground(badge_color(badge.foreground));
        if (graphics.FillEllipse(&outline, circle) != Gdiplus::Ok) return nullptr;
        circle.Inflate(-border, -border);
        if (graphics.FillEllipse(&background, circle) != Gdiplus::Ok) return nullptr;
        const auto label = taskbar_badge_label(badge.count);
        const std::wstring text(label.begin(), label.end());
        const float font_size = diameter * (label.size() == 1 ? 0.72f : label.size() == 2 ? 0.58f : 0.40f);
        Gdiplus::Font font(L"Segoe UI", font_size, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::StringFormat format(Gdiplus::StringFormat::GenericTypographic());
        format.SetAlignment(Gdiplus::StringAlignmentCenter);
        format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        format.SetFormatFlags(format.GetFormatFlags() | Gdiplus::StringFormatFlagsNoWrap);
        if (graphics.DrawString(text.c_str(), -1, &font, circle, &format,
                                &foreground) != Gdiplus::Ok) return nullptr;
        graphics.Flush(Gdiplus::FlushIntentionSync);
    }
    std::vector<BYTE> mask_bits(static_cast<std::size_t>((size + 15) / 16) * 2 * size, 0);
    mask.reset(::CreateBitmap(size, size, 1, 1, mask_bits.data()));
    if (!mask) return nullptr;
    ICONINFO info{};
    info.fIcon = TRUE;
    info.hbmColor = frame.get();
    info.hbmMask = mask.get();
    return ::CreateIconIndirect(&info);
}

WindowsTaskbarBadge::WindowsTaskbarBadge(HWND window) : window_(window) {
    original_large_ = reinterpret_cast<HICON>(::SendMessageW(window_, WM_GETICON, ICON_BIG, 0));
    original_small_ = reinterpret_cast<HICON>(::SendMessageW(window_, WM_GETICON, ICON_SMALL, 0));
    taskbar_created_ = ::RegisterWindowMessageW(L"TaskbarButtonCreated");
    ::SetWindowSubclass(window_, window_proc, reinterpret_cast<UINT_PTR>(this),
                        reinterpret_cast<DWORD_PTR>(this));
}

WindowsTaskbarBadge::~WindowsTaskbarBadge() {
    if (window_ && ::IsWindow(window_)) {
        ::RemoveWindowSubclass(window_, window_proc, reinterpret_cast<UINT_PTR>(this));
        apply_icons(original_large_, original_small_);
    }
    release_badged_icons();
}

void WindowsTaskbarBadge::apply_icons(HICON large_icon, HICON small_icon) {
    ::SendMessageW(window_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(large_icon));
    ::SendMessageW(window_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_icon));
}

void WindowsTaskbarBadge::release_badged_icons() {
    if (badged_large_) ::DestroyIcon(badged_large_);
    if (badged_small_) ::DestroyIcon(badged_small_);
    badged_large_ = nullptr;
    badged_small_ = nullptr;
}

bool WindowsTaskbarBadge::set(const TaskbarBadge& badge) {
    if (!window_ || !::IsWindow(window_) || badge.count < 0) return false;
    if (badge == badge_) return true;
    const auto previous = badge_;
    badge_ = badge;
    if (refresh()) return true;
    badge_ = previous;
    return false;
}

bool WindowsTaskbarBadge::refresh() {
    if (!window_ || !::IsWindow(window_)) return false;
    if (badge_.count == 0) {
        apply_icons(original_large_, original_small_);
        release_badged_icons();
        return true;
    }
    UINT dpi = ::GetDpiForWindow(window_);
    if (!dpi) dpi = 96;
    HICON large_icon = create_taskbar_badged_icon(
        original_large_, ::GetSystemMetricsForDpi(SM_CXICON, dpi), badge_);
    HICON small_icon = create_taskbar_badged_icon(
        original_small_, ::GetSystemMetricsForDpi(SM_CXSMICON, dpi), badge_);
    if (!large_icon || !small_icon) {
        if (large_icon) ::DestroyIcon(large_icon);
        if (small_icon) ::DestroyIcon(small_icon);
        return false;
    }
    apply_icons(large_icon, small_icon);
    release_badged_icons();
    badged_large_ = large_icon;
    badged_small_ = small_icon;
    return true;
}

LRESULT CALLBACK WindowsTaskbarBadge::window_proc(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data) {
    auto* badge = reinterpret_cast<WindowsTaskbarBadge*>(data);
    if (message == WM_NCDESTROY) {
        ::RemoveWindowSubclass(window, window_proc, id);
        badge->window_ = nullptr;
        return ::DefSubclassProc(window, message, wparam, lparam);
    }
    const auto result = ::DefSubclassProc(window, message, wparam, lparam);
    if (message == WM_DPICHANGED ||
        (badge->taskbar_created_ && message == badge->taskbar_created_)) {
        badge->refresh();
    }
    return result;
}

} // namespace acecode::desktop
#endif

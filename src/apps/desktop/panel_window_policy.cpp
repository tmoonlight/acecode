#include "panel_window_policy.hpp"

#include "linux_webview_scale_policy.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <system_error>

namespace acecode::desktop {

namespace {

constexpr std::string_view kPanelQueryKey = "ace_panel";
constexpr std::string_view kPanelChromeQueryKey = "ace_panel_chrome";
constexpr std::string_view kSlideShowQueryKey = "ace_show";
constexpr std::string_view kPanelMessagePrefix = "acecode:panel-window:";
constexpr std::string_view kPanelMessageSuffix = ":v1";
constexpr std::string_view kPanelResizePrefix = "resize:";
// 超出这个范围的 CSS 尺寸 / 坐标只可能是坏数据,直接当作没给。
constexpr int kMaxPanelCssExtent = 100'000;
constexpr int kMaxPanelCssCoordinate = 1'000'000;

char lower_ascii(char ch) {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
}

bool starts_with_ignoring_case(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) return false;
    for (std::size_t index = 0; index < prefix.size(); ++index) {
        if (lower_ascii(text[index]) != prefix[index]) return false;
    }
    return true;
}

int clamp_to_int(long long value) {
    return static_cast<int>(std::min<long long>(
        std::numeric_limits<int>::max(),
        std::max<long long>(std::numeric_limits<int>::min(), value)));
}

int scale_css(int value, double scale) {
    const double factor = std::isfinite(scale) && scale > 0.0 ? scale : 1.0;
    return clamp_to_int(std::llround(static_cast<double>(value) * factor));
}

std::optional<int> css_extent(const std::optional<int>& value) {
    if (!value || *value <= 0 || *value > kMaxPanelCssExtent) return std::nullopt;
    return value;
}

std::optional<int> css_coordinate(const std::optional<int>& value) {
    if (!value || *value < -kMaxPanelCssCoordinate || *value > kMaxPanelCssCoordinate) {
        return std::nullopt;
    }
    return value;
}

// 把外框收进工作区:先定尺寸(不小于 minimum、不大于工作区加上看不见的缩放边),
// 再把左上角挪到放得下的范围内。
WindowRect fit_panel_rect(WindowRect rect,
                          WindowRect work_area,
                          WindowFrameInsets invisible,
                          WindowSize minimum) {
    const long long max_width =
        static_cast<long long>(normalized_window_extent(work_area.left, work_area.right)) +
        invisible.left + invisible.right;
    const long long max_height =
        static_cast<long long>(normalized_window_extent(work_area.top, work_area.bottom)) +
        invisible.top + invisible.bottom;
    long long width = normalized_window_extent(rect.left, rect.right);
    long long height = normalized_window_extent(rect.top, rect.bottom);
    width = std::min(std::max<long long>(width, minimum.width), std::max<long long>(1, max_width));
    height =
        std::min(std::max<long long>(height, minimum.height), std::max<long long>(1, max_height));

    const long long min_left = static_cast<long long>(work_area.left) - invisible.left;
    const long long max_left = static_cast<long long>(work_area.right) + invisible.right - width;
    const long long min_top = static_cast<long long>(work_area.top) - invisible.top;
    const long long max_top = static_cast<long long>(work_area.bottom) + invisible.bottom - height;
    const long long left =
        std::max(min_left, std::min<long long>(rect.left, std::max(min_left, max_left)));
    const long long top =
        std::max(min_top, std::min<long long>(rect.top, std::max(min_top, max_top)));
    return {clamp_to_int(left), clamp_to_int(top), clamp_to_int(left + width),
            clamp_to_int(top + height)};
}

WindowRect offset_rect(WindowRect rect, int dx, int dy) {
    return {clamp_to_int(static_cast<long long>(rect.left) + dx),
            clamp_to_int(static_cast<long long>(rect.top) + dy),
            clamp_to_int(static_cast<long long>(rect.right) + dx),
            clamp_to_int(static_cast<long long>(rect.bottom) + dy)};
}

} // namespace

bool is_valid_panel_window_id(std::string_view id) {
    if (id.size() < 6 || id.size() > 64) return false;
    return std::all_of(id.begin(), id.end(), [](char ch) {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
               (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
    });
}

std::string web_origin(std::string_view url) {
    for (const unsigned char ch : url) {
        if (ch <= 0x20 || ch == 0x7f || ch == '\\') return {};
    }
    const bool https = starts_with_ignoring_case(url, "https://");
    if (!https && !starts_with_ignoring_case(url, "http://")) return {};
    const std::size_t authority_start = https ? 8 : 7;
    const std::size_t authority_end = url.find_first_of("/?#", authority_start);
    const std::string_view authority = url.substr(
        authority_start,
        authority_end == std::string_view::npos ? std::string_view::npos
                                                : authority_end - authority_start);
    // 带用户名口令的地址(http://a@b/)一律不认,避免把前半段误当成主机。
    if (authority.empty() || authority.find('@') != std::string_view::npos) return {};

    std::size_t host_end = 0;
    if (authority.front() == '[') {
        const std::size_t closing = authority.find(']');
        if (closing == std::string_view::npos) return {};
        host_end = closing + 1;
    } else {
        host_end = std::min(authority.find(':'), authority.size());
    }
    const std::string_view host = authority.substr(0, host_end);
    if (host.empty() || host == "[]") return {};

    unsigned int port = https ? 443U : 80U;
    if (host_end < authority.size()) {
        const std::string_view suffix = authority.substr(host_end);
        if (suffix.size() < 2 || suffix.front() != ':') return {};
        port = 0;
        for (const char ch : suffix.substr(1)) {
            if (ch < '0' || ch > '9') return {};
            port = port * 10U + static_cast<unsigned int>(ch - '0');
            if (port > 65535U) return {};
        }
        if (port == 0) return {};
    }

    std::string origin = https ? "https://" : "http://";
    for (const char ch : host) origin.push_back(lower_ascii(ch));
    origin.push_back(':');
    origin += std::to_string(port);
    return origin;
}

namespace {

// query 里第一个名为 key 的参数的值(与 URLSearchParams.get 一样只看第一个);没有则空。
// 这里用到的值都不含需要转义的字符,不做解码。
std::optional<std::string_view> first_query_value(std::string_view url, std::string_view key) {
    const std::size_t fragment = url.find('#');
    const std::string_view without_fragment = url.substr(0, fragment);
    const std::size_t question = without_fragment.find('?');
    if (question == std::string_view::npos) return std::nullopt;
    std::string_view query = without_fragment.substr(question + 1);
    while (!query.empty()) {
        const std::size_t separator = query.find('&');
        const std::string_view pair = query.substr(0, separator);
        query = separator == std::string_view::npos ? std::string_view{}
                                                    : query.substr(separator + 1);
        const std::size_t equals = pair.find('=');
        if (pair.substr(0, equals) != key) continue;
        return equals == std::string_view::npos ? std::string_view{} : pair.substr(equals + 1);
    }
    return std::nullopt;
}

// 各平台共用:去掉各自包装之后的命令字符串。
PanelWindowMessage parse_panel_window_command(std::string_view command) {
    if (command == "close") return {PanelWindowCommand::Close};
    if (command == "focus") return {PanelWindowCommand::Focus};
    if (command == "drag") return {PanelWindowCommand::Drag};
    if (command == "minimize") return {PanelWindowCommand::Minimize};
    if (command == "toggle-maximize") return {PanelWindowCommand::ToggleMaximize};
    if (command == "state") return {PanelWindowCommand::QueryState};
    if (command.substr(0, kPanelResizePrefix.size()) == kPanelResizePrefix) {
        // 方向拼错时拒绝而不是猜(同 parse_resize_direction 的约定)。
        if (const auto area = parse_resize_direction(command.substr(kPanelResizePrefix.size()))) {
            return {PanelWindowCommand::Resize, *area};
        }
    }
    return {};
}

} // namespace

std::optional<std::string> panel_window_request_id(std::string_view opener_url,
                                                   std::string_view request_url) {
    const std::string opener_origin = web_origin(opener_url);
    if (opener_origin.empty() || web_origin(request_url) != opener_origin) return std::nullopt;
    const auto value = first_query_value(request_url, kPanelQueryKey);
    if (!value || !is_valid_panel_window_id(*value)) return std::nullopt;
    return std::string(*value);
}

bool panel_window_wants_custom_chrome(std::string_view request_url) {
    const auto value = first_query_value(request_url, kPanelChromeQueryKey);
    return value && *value == "1";
}

bool panel_window_is_slide_show(std::string_view request_url) {
    const auto value = first_query_value(request_url, kSlideShowQueryKey);
    return value && *value == "1";
}

PanelWindowMessage parse_panel_window_message(std::string_view message) {
    if (message.size() <= kPanelMessagePrefix.size() + kPanelMessageSuffix.size() ||
        message.substr(0, kPanelMessagePrefix.size()) != kPanelMessagePrefix ||
        message.substr(message.size() - kPanelMessageSuffix.size()) != kPanelMessageSuffix) {
        return {};
    }
    return parse_panel_window_command(message.substr(
        kPanelMessagePrefix.size(),
        message.size() - kPanelMessagePrefix.size() - kPanelMessageSuffix.size()));
}

PanelWindowMessage parse_panel_window_mac_message(std::string_view body) {
    return parse_panel_window_command(body);
}

std::string panel_window_chrome_init_script(std::string_view os) {
    if (os != "windows" && os != "macos" && os != "linux") return {};
    return "window.__ACECODE_PANEL_WINDOW_CHROME__ = '" + std::string(os) + "';";
}

bool linux_desktop_frames_borderless_windows(std::string_view desktop_names,
                                             std::string_view kwin_compositing) {
    // Deepin 只在用显卡合成时画;GNOME 一直用显卡合成。KDE 不画,Xfce 的阴影很淡,
    // 关掉合成就没有。
    if (is_deepin_desktop(std::string(desktop_names))) {
        return kwin_compositing.empty() || kwin_compositing.substr(0, 2) == "gl";
    }
    while (!desktop_names.empty()) {
        const auto end = std::min(desktop_names.find(':'), desktop_names.size());
        if (desktop_names.substr(0, end) == "GNOME") return true;
        desktop_names.remove_prefix(std::min(end + 1, desktop_names.size()));
    }
    return false;
}

std::string panel_window_state_script(bool maximized, bool fullscreen) {
    return std::string("window.dispatchEvent(new CustomEvent('acecode:panel-window-state',"
                       "{detail:{maximized:") +
           (maximized ? "true" : "false") + ",fullscreen:" + (fullscreen ? "true" : "false") +
           "}}))";
}

PanelWindowFeatures parse_panel_window_features(std::string_view features) {
    PanelWindowFeatures result;
    const auto trimmed = [](std::string_view text) {
        while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
        while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
        return text;
    };
    while (!features.empty()) {
        const std::size_t separator = features.find(',');
        const std::string_view item = features.substr(0, separator);
        features = separator == std::string_view::npos ? std::string_view{}
                                                       : features.substr(separator + 1);
        const std::size_t equals = item.find('=');
        if (equals == std::string_view::npos) continue;
        const std::string_view key = trimmed(item.substr(0, equals));
        const std::string_view text = trimmed(item.substr(equals + 1));
        std::optional<int>* target = key == "left" ? &result.left
            : key == "top" ? &result.top
            : key == "width" ? &result.width
            : key == "height" ? &result.height
            : nullptr;
        int value = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (target && parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size()) {
            *target = value;
        }
    }
    return result;
}

bool panel_window_may_navigate(std::string_view panel_origin, std::string_view target_url) {
    return !panel_origin.empty() && web_origin(target_url) == panel_origin;
}

bool main_navigation_closes_panel(std::string_view panel_origin, std::string_view target_url) {
    const std::string target_origin = web_origin(target_url);
    return !target_origin.empty() && target_origin != panel_origin;
}

std::string panel_window_title(std::string_view document_title) {
    const auto is_space = [](unsigned char ch) { return ch <= 0x20 || ch == 0x7f; };
    const bool blank = std::all_of(document_title.begin(), document_title.end(), is_space);
    return blank ? std::string(kPanelWindowFallbackTitle) : std::string(document_title);
}

std::string panel_window_closed_script(std::string_view id) {
    if (!is_valid_panel_window_id(id)) return {};
    return "(function(){try{window.dispatchEvent(new CustomEvent("
           "'acecode:panel-window-closed',{detail:{id:'" +
           std::string(id) + "'}}));}catch(e){}})();";
}

bool window_background_is_dark(WindowBackgroundColor color) {
    // ITU-R BT.601 亮度,千分比权重;低于中点算深色。
    const int luminance = (299 * color.r + 587 * color.g + 114 * color.b) / 1000;
    return luminance < 128;
}

PanelWindowPlacement place_panel_window(const PanelWindowPlacementRequest& request) {
    const int dpi = request.opener_monitor.dpi > 0 ? request.opener_monitor.dpi : 96;
    const WindowFrameInsets& frame = request.frame;
    const WindowFrameInsets& invisible = request.invisible_frame;
    const WindowSize minimum{
        window_dip_to_pixels(kMinimumPanelWindowWidthDip, dpi),
        window_dip_to_pixels(kMinimumPanelWindowHeightDip, dpi),
    };
    const int step = std::max(1, window_dip_to_pixels(kPanelWindowCascadeStepDip, dpi));
    const int open_panels = std::min(std::max(0, request.open_panels), 16);

    // 外框尺寸的三个来源。
    const auto feature_width = css_extent(request.features.width);
    const auto feature_height = css_extent(request.features.height);
    std::optional<WindowSize> feature_size;
    if (feature_width && feature_height) {
        feature_size = WindowSize{
            clamp_to_int(static_cast<long long>(scale_css(*feature_width, request.content_scale)) +
                         frame.left + frame.right),
            clamp_to_int(static_cast<long long>(scale_css(*feature_height, request.content_scale)) +
                         frame.top + frame.bottom),
        };
    }
    std::optional<WindowSize> remembered_size;
    if (request.remembered) {
        // 记住的尺寸按当时的 DPI 换算到主窗口所在显示器的 DPI。
        const int saved_dpi = request.remembered->dpi > 0 ? request.remembered->dpi : 96;
        const auto rescale = [dpi, saved_dpi](int extent) {
            return clamp_to_int(
                std::max<long long>(1, static_cast<long long>(extent) * dpi / saved_dpi));
        };
        remembered_size = WindowSize{
            rescale(normalized_window_extent(request.remembered->rect.left,
                                             request.remembered->rect.right)),
            rescale(normalized_window_extent(request.remembered->rect.top,
                                             request.remembered->rect.bottom)),
        };
    }
    const WindowSize default_size{
        clamp_to_int(static_cast<long long>(window_dip_to_pixels(kDefaultPanelWindowWidthDip, dpi)) +
                     frame.left + frame.right),
        clamp_to_int(static_cast<long long>(window_dip_to_pixels(kDefaultPanelWindowHeightDip, dpi)) +
                     frame.top + frame.bottom),
    };
    const auto rect_at = [](long long left, long long top, WindowSize size) {
        return WindowRect{clamp_to_int(left), clamp_to_int(top), clamp_to_int(left + size.width),
                          clamp_to_int(top + size.height)};
    };

    // 1. 网页明确给了位置(拖出面板时的落点)。
    const auto feature_left = css_coordinate(request.features.left);
    const auto feature_top = css_coordinate(request.features.top);
    if (feature_left && feature_top) {
        const WindowSize size =
            feature_size ? *feature_size : remembered_size ? *remembered_size : default_size;
        // left / top 指的是看得见的窗口边,外框要再让出隐形缩放边。
        const WindowRect requested = rect_at(
            static_cast<long long>(scale_css(*feature_left, request.screen_scale)) - invisible.left,
            static_cast<long long>(scale_css(*feature_top, request.screen_scale)) - invisible.top,
            size);
        const auto monitor = desktop_monitor_for_rect(requested, request.monitors);
        return {fit_panel_rect(requested,
                               monitor ? monitor->work_area : request.opener_monitor.work_area,
                               invisible, minimum),
                false};
    }

    // 2. 记住的位置还在某块显示器上。
    if (request.remembered) {
        const auto saved_monitor =
            desktop_monitor_for_rect(request.remembered->rect, request.monitors);
        if (saved_monitor && request.remembered->dpi == saved_monitor->dpi &&
            desktop_window_visible_in_work_area(request.remembered->rect, invisible,
                                                saved_monitor->work_area)) {
            // 已经开着别的面板窗口时错开,免得完全叠在一起。
            const WindowRect shifted =
                offset_rect(request.remembered->rect, step * open_panels, step * open_panels);
            return {fit_panel_rect(shifted, saved_monitor->work_area, invisible, minimum),
                    request.remembered->maximized};
        }
    }

    // 3. 放在主窗口所在显示器上,相对主窗口错开。
    const WindowSize size =
        remembered_size ? *remembered_size : feature_size ? *feature_size : default_size;
    const long long shift = static_cast<long long>(step) * (1 + open_panels);
    const WindowRect cascaded = rect_at(static_cast<long long>(request.opener.left) + shift,
                                        static_cast<long long>(request.opener.top) + shift, size);
    return {fit_panel_rect(cascaded, request.opener_monitor.work_area, invisible, minimum),
            request.remembered && request.remembered->maximized};
}

} // namespace acecode::desktop

#include "splash_window_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace acecode::desktop {
namespace {

bool is_opaque(std::uint32_t pixel) { return (pixel >> 24u) >= 128u; }

}  // namespace

SplashLayout splash_layout(int area_width, int area_height, double scale) {
    const int area_w = std::max(1, area_width);
    const int area_h = std::max(1, area_height);
    const int icon = std::clamp(std::min(area_w, area_h) / 6, 160, 256);
    // 图标上方留一点空,方砖绽开的过冲和落地震动不会被窗口边缘切掉。
    const int top = std::max(8, icon / 16);
    const int width = std::min(std::max(icon + 96, 520), std::max(icon, area_w - 32));
    const auto pixels = [scale](int logical) {
        return static_cast<int>(std::lround(logical * std::max(scale, 0.5)));
    };
    SplashLayout layout;
    layout.window_width = pixels(width);
    layout.window_height = pixels(top + icon + 64);
    layout.icon_size = pixels(icon);
    layout.icon_top = pixels(top);
    layout.status_top = pixels(top + icon + 8);
    return layout;
}

std::vector<SplashSpan> splash_opaque_spans(const std::vector<std::uint32_t>& pixels, int width) {
    std::vector<SplashSpan> spans;
    if (width <= 0) return spans;
    const int height = static_cast<int>(pixels.size() / static_cast<std::size_t>(width));
    std::size_t previous_begin = 0;
    std::size_t previous_end = 0;
    std::vector<SplashSpan> row;
    for (int y = 0; y < height; ++y) {
        row.clear();
        const std::uint32_t* line = pixels.data() + static_cast<std::size_t>(y) * width;
        for (int x = 0; x < width;) {
            if (!is_opaque(line[x])) {
                ++x;
                continue;
            }
            const int start = x;
            while (x < width && is_opaque(line[x])) ++x;
            row.push_back({start, y, x - start, 1});
        }
        const bool same = row.size() == previous_end - previous_begin &&
            std::equal(row.begin(), row.end(), spans.begin() + previous_begin,
                       [](const SplashSpan& now, const SplashSpan& above) {
                           return now.x == above.x && now.width == above.width;
                       });
        if (same) {
            for (std::size_t i = previous_begin; i < previous_end; ++i) ++spans[i].height;
            continue;
        }
        previous_begin = spans.size();
        spans.insert(spans.end(), row.begin(), row.end());
        previous_end = spans.size();
    }
    return spans;
}

SplashRows splash_changed_rows(const std::vector<std::uint32_t>& before,
                               const std::vector<std::uint32_t>& after, int width) {
    if (width <= 0) return {};
    const int height = static_cast<int>(after.size() / static_cast<std::size_t>(width));
    if (before.size() != after.size()) return {0, height};
    const auto changed = [&before, &after, width](int y) {
        const auto offset = static_cast<std::ptrdiff_t>(y) * width;
        return !std::equal(after.begin() + offset, after.begin() + offset + width,
                           before.begin() + offset);
    };
    SplashRows rows{0, height};
    while (rows.first < rows.last && !changed(rows.first)) ++rows.first;
    while (rows.last > rows.first && !changed(rows.last - 1)) --rows.last;
    return rows;
}

double splash_scale_from_x_resources(const std::string& resources) {
    static const std::string kKey = "Xft.dpi:";
    std::size_t at = 0;
    while ((at = resources.find(kKey, at)) != std::string::npos) {
        if (at == 0 || resources[at - 1] == '\n') {
            const double dpi = std::strtod(resources.c_str() + at + kKey.size(), nullptr);
            if (dpi >= 96.0 && dpi <= 96.0 * 4.0) return dpi / 96.0;
            return 1.0;
        }
        at += kKey.size();
    }
    return 1.0;
}

}  // namespace acecode::desktop

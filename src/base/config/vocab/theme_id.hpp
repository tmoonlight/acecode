#pragma once

#include <algorithm>
#include <string>

namespace acecode::themes {

inline constexpr char kNationalDayThemeId[] = "national-day-2026";

inline bool is_downloadable_theme(const std::string& id) {
    return id == "eva-01" || id == kNationalDayThemeId;
}

// 随程序打包的主题:配色、图片和首页动画都在前端资源里(web/src/lib/bundledThemes.js),
// 不经下载目录,也不写进 themes/<id>/。因此不算「可下载」,保存时不查是否已安装。
inline constexpr char kNewYearThemeId[] = "new-year-2027";

inline bool is_bundled_theme(const std::string& id) {
    return id == kNewYearThemeId;
}

// Local themes are data packages, never arbitrary filesystem paths.
inline bool is_local_theme(const std::string& id) {
    return id.size() > 3 && id.size() <= 64 && id.compare(0, 3, "ai-") == 0 &&
        id[3] != '-' && id.back() != '-' && id.find("--") == std::string::npos &&
        std::all_of(id.begin() + 3, id.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
        });
}

} // namespace acecode::themes

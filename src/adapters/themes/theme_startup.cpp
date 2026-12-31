// 节日主题「第一次打开时自动启用」的领取记录。标记目录 themes/.<主题 ID>-attempted 存在 = 这台电脑已经换过一次;
// 里面的 previous.json 是换之前的外观,用户点「还原旧主题」或「使用该主题」之后删掉。
#include "theme_store.hpp"

#include "utils/atomic_file.hpp"
#include "utils/generated_file_names.hpp"
#include "utils/utf8_path.hpp"

#include <fstream>

namespace acecode::themes {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {
constexpr char kPrevious[] = "previous.json";

fs::path marker_directory(const fs::path& root, const std::string& id) {
    return compatible_generated_path(root, "." + id + "-attempted");
}

void require_bundled(const std::string& id) {
    if (!is_bundled_theme(id)) throw ThemeError(404, "THEME_NOT_FOUND", "Unknown startup theme");
}

bool create_marker(const fs::path& root, const std::string& id) {
    // Atomic directory creation arbitrates across windows, stores and processes.
    // Retain the marker on failure or interruption: this is one attempt, not a retry policy.
    std::error_code ec;
    fs::create_directories(root, ec);
    if (ec) throw ThemeError(500, "THEME_SAVE_FAILED", "Could not save startup theme attempt");
    const bool claimed = fs::create_directory(marker_directory(root, id), ec);
    if (ec) throw ThemeError(500, "THEME_SAVE_FAILED", "Could not save startup theme attempt");
    return claimed;
}
} // namespace

json ThemeStore::claim_startup_theme() {
    return {{"id", kNationalDayThemeId}, {"claimed", create_marker(root_, kNationalDayThemeId)}};
}

json ThemeStore::startup_theme(const std::string& id) const {
    require_bundled(id);
    json previous;
    std::ifstream input(marker_directory(root_, id) / kPrevious, std::ios::binary);
    if (input) previous = json::parse(input, nullptr, false);
    if (!previous.is_object()) previous = nullptr;
    return {{"id", id}, {"claimed", false}, {"previous", std::move(previous)}};
}

json ThemeStore::claim_startup_theme(const std::string& id, const json& previous) {
    require_bundled(id);
    if (!create_marker(root_, id)) return startup_theme(id);
    const auto file = marker_directory(root_, id) / kPrevious;
    if (!atomic_write_file(path_to_utf8(file), previous.dump()))
        throw ThemeError(500, "THEME_SAVE_FAILED", "Could not save the previous appearance");
    return {{"id", id}, {"claimed", true}, {"previous", previous}};
}

json ThemeStore::settle_startup_theme(const std::string& id) {
    require_bundled(id);
    std::error_code ec;
    fs::remove(marker_directory(root_, id) / kPrevious, ec);
    if (ec) throw ThemeError(500, "THEME_SAVE_FAILED", "Could not save the theme choice");
    return startup_theme(id);
}

} // namespace acecode::themes

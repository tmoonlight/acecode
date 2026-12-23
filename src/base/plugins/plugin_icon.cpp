#include "plugins/plugin_icon.hpp"

#include "utils/utf8_path.hpp"

#include <algorithm>
#include <system_error>
#include <vector>

namespace acecode::plugins {

namespace fs = std::filesystem;

std::optional<PluginIconFile> find_plugin_icon(const fs::path& plugin_root,
                                               const PluginManifest& manifest) {
    std::vector<std::string> candidates = manifest.icon_paths;
    candidates.insert(candidates.end(), {"icon.png", "icon.webp", "icon.jpg"});
    for (const auto& relative : candidates) {
        // 越界的路径(..、绝对路径、经链接跳出)在这里被拒绝。
        const auto path = resolve_contained_path(plugin_root, relative);
        if (!path) continue;
        std::string extension = path_to_utf8(path->extension());
        std::transform(extension.begin(), extension.end(), extension.begin(), [](char c) {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        });
        if (extension == ".svg") continue;
        std::error_code ec;
        if (!fs::is_regular_file(*path, ec)) continue;
        const auto size = fs::file_size(*path, ec);
        if (ec || size == 0 || size > kMaxPluginIconBytes) continue;
        const auto modified = fs::last_write_time(*path, ec);
        if (ec) continue;
        return PluginIconFile{*path, std::to_string(size) + "-" +
                                         std::to_string(modified.time_since_epoch().count())};
    }
    return std::nullopt;
}

} // namespace acecode::plugins

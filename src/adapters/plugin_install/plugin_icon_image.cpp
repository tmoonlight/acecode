#include "plugin_install/plugin_icon_image.hpp"

#include "image/image_processor.hpp"
#include "plugins/plugin_store.hpp"
#include "utils/utf8_path.hpp"

#include <fstream>
#include <system_error>
#include <utility>

namespace acecode::plugins {

std::optional<PluginIconImage> plugin_icon_from_bytes(std::string bytes) {
    if (bytes.empty() || bytes.size() > kMaxPluginIconBytes) return std::nullopt;
    auto mime = image::image_mime_from_bytes(bytes);
    if (mime != "image/png" && mime != "image/jpeg" && mime != "image/gif" && mime != "image/webp") {
        return std::nullopt;
    }
    return PluginIconImage{std::move(bytes), std::move(mime)};
}

std::optional<PluginIconImage> read_plugin_icon(const PluginIconFile& icon) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(icon.path, ec);
    if (ec || size == 0 || size > kMaxPluginIconBytes) return std::nullopt;
    std::ifstream input(icon.path, std::ios::binary);
    if (!input) return std::nullopt;
    std::string bytes(static_cast<std::size_t>(size), '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (input.gcount() != static_cast<std::streamsize>(bytes.size())) return std::nullopt;
    return plugin_icon_from_bytes(std::move(bytes));
}

std::optional<PluginIconImage> read_installed_plugin_icon(const std::string& data_dir,
                                                          const std::string& name) {
    const auto record = find_installed_plugin(data_dir, name);
    if (!record) return std::nullopt;
    const auto root = path_from_utf8(record->install_path);
    const auto loaded = load_plugin_manifest(root);
    if (!loaded.manifest) return std::nullopt;
    const auto icon = find_plugin_icon(root, *loaded.manifest);
    return icon ? read_plugin_icon(*icon) : std::nullopt;
}

} // namespace acecode::plugins

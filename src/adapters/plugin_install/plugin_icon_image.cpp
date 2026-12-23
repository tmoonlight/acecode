#include "plugin_install/plugin_icon_image.hpp"

#include "image/image_processor.hpp"
#include "plugins/plugin_store.hpp"
#include "utils/utf8_path.hpp"

#include <fstream>
#include <system_error>

namespace acecode::plugins {

std::optional<PluginIconImage> read_plugin_icon(const PluginIconFile& icon) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(icon.path, ec);
    if (ec || size == 0 || size > kMaxPluginIconBytes) return std::nullopt;
    std::ifstream input(icon.path, std::ios::binary);
    if (!input) return std::nullopt;
    PluginIconImage out;
    out.bytes.resize(static_cast<std::size_t>(size));
    input.read(out.bytes.data(), static_cast<std::streamsize>(out.bytes.size()));
    if (input.gcount() != static_cast<std::streamsize>(out.bytes.size())) return std::nullopt;
    out.mime = image::image_mime_from_bytes(out.bytes);
    if (out.mime != "image/png" && out.mime != "image/jpeg" &&
        out.mime != "image/gif" && out.mime != "image/webp") {
        return std::nullopt;
    }
    return out;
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

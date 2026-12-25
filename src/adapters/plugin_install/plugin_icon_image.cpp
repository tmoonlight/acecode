#include "plugin_install/plugin_icon_image.hpp"

#include "image/image_processor.hpp"
#include "plugins/plugin_store.hpp"
#include "utils/utf8_path.hpp"
#include "utils/uuid.hpp"

#include <algorithm>
#include <fstream>
#include <system_error>
#include <utility>

namespace acecode::plugins {

namespace fs = std::filesystem;

namespace {

fs::path catalog_icon_dir(const std::string& data_dir) {
    return path_from_utf8(plugins_home_dir(data_dir)) / "catalog-icons";
}

} // namespace

std::optional<PluginIconImage> plugin_icon_from_bytes(std::string bytes) {
    if (bytes.empty() || bytes.size() > kMaxPluginIconBytes) return std::nullopt;
    auto mime = image::image_mime_from_bytes(bytes);
    if (mime != "image/png" && mime != "image/jpeg" && mime != "image/gif" && mime != "image/webp") {
        return std::nullopt;
    }
    return PluginIconImage{std::move(bytes), std::move(mime), {}};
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
    auto image = plugin_icon_from_bytes(std::move(bytes));
    if (image) image->version = icon.version;
    return image;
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

std::optional<PluginIconImage> read_catalog_icon(const std::string& data_dir, const std::string& key) {
    return read_plugin_icon({catalog_icon_dir(data_dir) / key, {}});
}

void store_catalog_icon(const std::string& data_dir,
                        const std::string& key,
                        const PluginIconImage& image,
                        const std::vector<std::string>& current_keys) {
    const fs::path dir = catalog_icon_dir(data_dir);
    std::error_code ec;
    fs::create_directories(dir, ec);
    // 先写到各自的临时名再改名:几个 daemon 同时取同一个图标时,别的进程读到的总是完整的文件。
    const fs::path staged = dir / (key + "." + generate_uuid());
    std::ofstream out(staged, std::ios::binary | std::ios::trunc);
    out.write(image.bytes.data(), static_cast<std::streamsize>(image.bytes.size()));
    out.close();
    if (out.fail()) ec = std::make_error_code(std::errc::io_error);
    else fs::rename(staged, dir / key, ec);
    if (ec) fs::remove(staged, ec);

    // 按文件名开头的 key 认:目录里还有的插件,别的 daemon 正在写的临时文件也不动。
    std::vector<fs::path> stale;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = path_to_utf8(it->path().filename()).substr(0, key.size());
        if (std::find(current_keys.begin(), current_keys.end(), name) == current_keys.end()) stale.push_back(it->path());
    }
    for (const auto& path : stale) fs::remove(path, ec);
}

} // namespace acecode::plugins

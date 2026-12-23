#pragma once

// 插件自带的图标在哪里。插件页用它代替统一的插头图标,读取见 plugin_install/plugin_icon_image.hpp。
//
// 取第一个存在的:Codex 说明文件的 interface.logo → interface.composerIcon →
// 插件根目录的 icon.png / icon.webp / icon.jpg。不认 SVG:浏览器直接打开它时能执行里面的脚本。

#include "plugins/plugin_manifest.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace acecode::plugins {

inline constexpr std::uintmax_t kMaxPluginIconBytes = 1024 * 1024;

struct PluginIconFile {
    std::filesystem::path path;
    // 由大小和修改时间得来,换了图就会变,页面按它缓存。
    std::string version;
};

// 只看文件在不在、大小合不合适,不读内容(插件列表里每个插件都要问一次)。
std::optional<PluginIconFile> find_plugin_icon(const std::filesystem::path& plugin_root,
                                               const PluginManifest& manifest);

} // namespace acecode::plugins

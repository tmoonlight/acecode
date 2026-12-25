#pragma once

// 读出插件自带的图标,交给页面。只认位图(PNG / JPEG / GIF / WebP),类型按内容判断,不看扩展名。

#include "plugins/plugin_icon.hpp"

#include <optional>
#include <string>

namespace acecode::plugins {

struct PluginIconImage {
    std::string bytes;
    std::string mime;
};

std::optional<PluginIconImage> plugin_icon_from_bytes(std::string bytes);

std::optional<PluginIconImage> read_plugin_icon(const PluginIconFile& icon);

// 按名字读已安装插件的图标,停用的插件也能读。
std::optional<PluginIconImage> read_installed_plugin_icon(const std::string& data_dir,
                                                          const std::string& name);

} // namespace acecode::plugins

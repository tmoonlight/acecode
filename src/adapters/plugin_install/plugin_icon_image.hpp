#pragma once

// 读出插件自带的图标,交给页面。只认位图(PNG / JPEG / GIF / WebP),类型按内容判断,不看扩展名。

#include "plugins/plugin_icon.hpp"

#include <optional>
#include <string>
#include <vector>

namespace acecode::plugins {

struct PluginIconImage {
    std::string bytes;
    std::string mime;
    std::string version; // 已安装插件的图标版本,与报告里的 icon 相同;目录里的图标不填
};

std::optional<PluginIconImage> plugin_icon_from_bytes(std::string bytes);

std::optional<PluginIconImage> read_plugin_icon(const PluginIconFile& icon);

// 按名字读已安装插件的图标,停用的插件也能读。
std::optional<PluginIconImage> read_installed_plugin_icon(const std::string& data_dir,
                                                          const std::string& name);

// 官方目录里插件的图标,存在 <data_dir>/plugins/catalog-icons/<key>。key 是插件包的 SHA-256,
// 包不变图标就不变,所以存下来之后不过期;插件出新版本就是新的 key。桌面版几个工作区的
// daemon 共用这个目录。调用方保证 key 是合格的哈希。
std::optional<PluginIconImage> read_catalog_icon(const std::string& data_dir, const std::string& key);

// 存一个图标,并删掉 current_keys(此刻目录里的全部 key)之外的文件。写不进去不算错,下次再取。
void store_catalog_icon(const std::string& data_dir,
                        const std::string& key,
                        const PluginIconImage& image,
                        const std::vector<std::string>& current_keys);

} // namespace acecode::plugins

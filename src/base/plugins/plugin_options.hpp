#pragma once

// 插件选项的唯一写入口,以及敏感值的读取、搬迁与清除(openspec add-plugin-settings-actions)。
//
// 设置页、命令行、消息通道连接程序交还的选项、插件程序与插件页面写选项,全部经
// write_plugin_options:同一套校验,只写本插件声明过的键;值没变就什么都不做(不写记录、
// 不加 revision),否则连接程序启动时回填会触发重启、再回填,循环下去。

#include "plugins/plugin_manifest.hpp"
#include "plugins/plugin_store.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace acecode::plugins {

struct PluginOptionsWrite {
    bool ok = false;
    int status = 200;          // 失败时给接口用的 HTTP 状态
    std::string code;          // PLUGIN_NOT_FOUND / PLUGIN_BROKEN / BAD_OPTIONS / PLUGIN_SAVE_FAILED
    std::string error;
    std::vector<std::string> changed;  // 值真的变了的键(敏感键只给名字)
    std::int64_t revision = 0;         // 写之后的 options_revision
};

PluginOptionsWrite write_plugin_options(const std::string& data_dir,
                                        const std::string& name,
                                        const nlohmann::json& values);

// 记录里登记了、说明文件也声明为敏感的选项的值。读不到的跳过。store_id 为空时返回空对象。
nlohmann::json read_plugin_secret_options(const std::string& data_dir,
                                          const std::string& store_id,
                                          const InstalledPlugin& record,
                                          const PluginManifest& manifest);

// 说明文件把某个选项改成 sensitive 之后,安装记录里留着的明文搬进凭据库并从记录里删掉。
// 安装 / 升级时调用。返回搬走的键。
std::vector<std::string> migrate_plaintext_plugin_secrets(const std::string& data_dir,
                                                          const std::string& name,
                                                          const PluginManifest& manifest,
                                                          std::string* error = nullptr);

// 卸载时删掉这个插件在凭据库里的全部条目。
void erase_plugin_secrets(const std::string& data_dir, const InstalledPlugin& record);

} // namespace acecode::plugins

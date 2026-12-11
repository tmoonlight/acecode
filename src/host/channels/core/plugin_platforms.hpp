#pragma once

// 外部平台插件清单(openspec add-channel-platform-plugins D1):
// 清单有两个来源:<data_dir>/connectors/*/channel-platform.json,以及已启用插件根目录里的
// channel-platform.json。合法的清单变成一条 PlatformSpec(plugin 字段非空),由调用方交给
// register_plugin_platforms;daemon 启动时扫一次,之后在运行期对账(apps/daemon/im_channels)。
// 不合法的清单整份跳过,原因进 errors(由调用方写日志),不影响其它平台。

#include "channels/core/platforms.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace acecode::channels::core {

inline constexpr const char* kPluginManifestFile = "channel-platform.json";
inline constexpr const char* kPluginManifestSchema = "acecode.channel-platform.v1";

// manifest_dir 为清单所在目录(用于解析相对 command 与替换 ${manifest_dir})。
std::optional<PlatformSpec> parse_plugin_manifest(const nlohmann::json& manifest,
                                                  const std::filesystem::path& manifest_dir, std::string* error);

struct PluginScanResult {
    std::vector<PlatformSpec> platforms;
    std::vector<std::string> errors;  // 每条一行,带清单路径,不含清单以外的内容
};

// connectors_root 不存在时返回空结果。同名插件只保留按目录名排序后的第一个。
PluginScanResult scan_plugin_platforms(const std::filesystem::path& connectors_root);

// 读一份清单文件;清单目录就是文件所在目录。失败时返回空并写 error(不含清单以外的内容)。
std::optional<PlatformSpec> load_plugin_manifest_file(const std::filesystem::path& manifest_path,
                                                      std::string* error);
// 清单的 labelOption / descriptionOption:插件选项里对应的值非空且不超长时替换 label / description,
// 否则保留清单里的默认值。options 是插件已保存的选项(含默认值)。
void apply_plugin_display_options(PlatformSpec& spec, const nlohmann::json& options);
// 把 extra 并进 base:extra 里与 base 已有平台同名的条目跳过并记一条 error。
void merge_plugin_platforms(PluginScanResult& base, PluginScanResult extra);

} // namespace acecode::channels::core

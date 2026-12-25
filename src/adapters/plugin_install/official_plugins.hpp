#pragma once

// 官方插件目录:主题工坊站点 /api/plugins 上架的插件(地址由更新源推出,与主题工坊同一
// 规则)。插件页用它列出「还没安装的官方插件」并一键安装。
//
// 安装只认目录里出现过的条目:客户端只传条目 key(即插件包的 SHA-256),下载地址由
// 服务端按工坊地址拼出,下载后按 key 核对 SHA-256 再走普通安装流程。客户端不能借这个
// 接口让 daemon 去下载任意地址。
//
// 目录按更新源缓存(成功 10 分钟、失败 1 分钟),打开插件页不会每次都等网络;页面的
// 刷新按钮传 refresh 跳过缓存。

#include "network/http.hpp"
#include "plugin_install/plugin_icon_image.hpp"
#include "plugin_install/plugin_install.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace acecode::plugins {

struct OfficialPluginTransport {
    std::function<upgrade::HttpTextResult(const std::string& url)> fetch;
    std::function<upgrade::DownloadResult(const std::string& url, const std::filesystem::path& output)> download;
    std::function<std::string(const std::string& url)> fetch_icon;
};

// 默认走 libcurl(目录 8 秒、下载 120 秒超时)。
OfficialPluginTransport default_official_plugin_transport();

struct OfficialCatalog {
    bool ok = false;
    std::string error;                                  // 不可用时的原因(英文,写日志与返回给页面)
    std::string workshop;                               // 工坊根地址,末尾带 /
    nlohmann::json plugins = nlohmann::json::array();   // 每项:key/name/displayName/version/description/
                                                        // author/license/homepage/bytes/components/hasIcon 与
                                                        // installed/installedVersion/updateAvailable
};

class OfficialPluginCatalog {
public:
    explicit OfficialPluginCatalog(OfficialPluginTransport transport = default_official_plugin_transport());

    // 目录合并本机安装状态。目录拿不到时 ok=false、plugins 为空,调用方照常显示已安装的插件。
    OfficialCatalog list(const std::string& data_dir, const std::string& update_base, bool refresh = false);

    // 只读取当前目录明确提供的图标，不下载插件包。每个 key 只向工坊取一次，之后读本机存的那份。
    std::optional<PluginIconImage> icon(const std::string& data_dir,
                                        const std::string& update_base,
                                        const std::string& key);

    // 按 key 安装目录里的一个插件:先下载、核对,再在 install_mutex(可为空)保护下安装。
    // 新装默认启用,覆盖安装保留原来的启用状态与选项。
    InstallOutcome install(const std::string& data_dir,
                           const std::string& update_base,
                           const std::string& key,
                           std::mutex* install_mutex = nullptr);

private:
    struct Fetched {
        std::string error;
        std::string workshop;
        std::vector<nlohmann::json> entries;
    };
    // 目录、取图和安装请求与缓存共享只读快照，避免每个图标都复制完整目录。
    using Snapshot = std::shared_ptr<const Fetched>;
    Snapshot fetched(const std::string& update_base, bool refresh);

    OfficialPluginTransport transport_;
    std::mutex mu_;
    std::mutex icon_store_mu_; // 存图标时会清理旧文件,同一进程里一个一个来
    std::string cached_base_;
    std::chrono::steady_clock::time_point cached_at_{};
    Snapshot cache_;
};

} // namespace acecode::plugins

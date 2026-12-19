#pragma once

// daemon 托管的消息通道(QQ、微信、飞书、钉钉、Telegram、Discord、LINE,openspec add-desktop-im-channels design D2 / D12):
// 把 SessionRegistry、会话目录、模型切换、技能展开接到通道宿主上。
// WS 推送经 broadcast 回调发出;宿主先于 WebServer 构造,调用方在 WebServer 建好后再接上。

#include "channels/core/host.hpp"
#include "channels/core/plugin_platforms.hpp"
#include "remote_control/rc_session_navigation.hpp"
#include "utils/joining_thread.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <vector>

namespace acecode {
struct AppConfig;
class SessionClient;
class SessionRegistry;
} // namespace acecode

namespace acecode::daemon {

struct ImChannelDeps {
    SessionRegistry* registry = nullptr;
    SessionClient* client = nullptr;
    AppConfig* config = nullptr;  // 读 saved_models 等(持 config_mu 共享锁);/verbose 改它(独占锁)
    std::shared_mutex* config_mu = nullptr;
    std::function<std::vector<rc::RcSessionTarget>(const std::optional<std::string>&)> catalog;
    channels::core::Broadcast broadcast;
    // 以下只有端到端测试会改:平台接入地址、扫码门户与数据根目录(为空时用 im_channels_root())。
    channels::core::HostEndpoints endpoints;
    im::qqbot::BindOptions bind;
    im::weixin::LoginOptions weixin_login;
    std::filesystem::path root;
    // 测试用:在宿主创建前调整服务(传输层参数、LINE 的隧道与回调端口等)。
    std::function<void(channels::core::HostServices&)> tune_services;
};

// 通道数据根目录 <data_dir>/channels,与 WhatsApp 的 channels/whatsapp 并列。
std::filesystem::path im_channels_root();

std::unique_ptr<channels::core::ChannelHost> make_im_channel_host(ImChannelDeps deps);

// 外部平台插件清单所在的连接器目录 <data_dir>/connectors(openspec add-channel-platform-plugins D1)。
std::filesystem::path im_channel_plugins_root();
// 当前应当存在的插件平台:已启用插件(全局层)根目录里的清单,加上连接器目录里的清单。
// 同名时插件里的生效:插件的钩子常会把同一份连接器再拷进连接器目录,那份副本只是旧做法的产物。
// 插件带来的平台,子进程环境里有该插件的目录、数据目录与选项(与插件钩子同一套变量)。
channels::core::PluginScanResult collect_im_channel_platforms(const std::filesystem::path& connectors_root);
// 按 collect_im_channel_platforms 的结果注册插件平台;返回注册成功的平台名。
// 宿主创建前调一次;之后的变化交给 ImChannelPlatformSync。
std::vector<std::string> register_im_channel_plugins(const std::filesystem::path& connectors_root);

// 运行期让消息通道跟上插件与连接器目录的变化,不用重启 daemon:装 / 卸 / 启停插件、改插件选项、
// 连接器目录里多了或少了清单之后,平台卡片随之出现、消失或换用新的程序与选项。
// 对账有三个入口:插件管理操作之后、设置页取通道列表时(都调 sync_now),以及后台每隔 interval
// 一次(别的 daemon、命令行或插件钩子做的改动靠它发现)。
class ImChannelPlatformSync {
public:
    ImChannelPlatformSync(channels::core::ChannelHost& host, std::filesystem::path connectors_root,
                          std::chrono::milliseconds interval = std::chrono::seconds(5));
    ~ImChannelPlatformSync();
    ImChannelPlatformSync(const ImChannelPlatformSync&) = delete;
    ImChannelPlatformSync& operator=(const ImChannelPlatformSync&) = delete;

    void start();
    // 必须先于宿主的 stop():停下之后不再有新的对账。
    void stop();
    // 立即对账一次,任意线程可调;平台没变时什么都不做。
    void sync_now();

private:
    void loop();

    channels::core::ChannelHost& host_;
    std::filesystem::path connectors_root_;
    std::chrono::milliseconds interval_;
    std::mutex sync_mu_;                    // 串行化对账
    std::vector<std::string> logged_errors_;  // 上次写进日志的清单问题;没变就不重复写
    std::map<std::string, std::uint64_t> live_revisions_;  // 各平台已交给连接程序的 liveOptions revision
    std::mutex wake_mu_;
    std::condition_variable wake_;
    bool stopping_ = false;                 // 持 wake_mu_ 访问
    acecode::JoiningThread thread_;
};

} // namespace acecode::daemon

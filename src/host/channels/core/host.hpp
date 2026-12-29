#pragma once

// 消息通道宿主(design D4 / D9 / D12):在 daemon 里托管各平台运行时(清单见 platforms.hpp),
// 承接设置页的全部操作,运行扫码绑定流程(QQ、微信),并负责跨平台的会话绑定转移。
// 每个平台的数据在 <root>/<platform>/ 下(root 通常是 ~/.acecode/channels)。

#include "channels/core/host_services.hpp"
#include "channels/core/platform_adapters.hpp"
#include "channels/core/platforms.hpp"
#include "utils/joining_thread.hpp"
#include "utils/lifetime_token.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace acecode::channels::core {

class ChannelHost {
public:
    ChannelHost(std::filesystem::path root, HostServices services);
    ~ChannelHost();
    ChannelHost(const ChannelHost&) = delete;
    ChannelHost& operator=(const ChannelHost&) = delete;

    void start();
    void stop();

    // 按当前平台表(platforms.hpp)对账,任意线程可调,平台表没变时什么都不做:
    //   新出现的平台   建运行时;宿主已启动就立即启动它(之前开着的会自动连接)
    //   清单变了的平台 停掉再启动,连接用新的程序与环境变量
    //   消失的平台     停掉并从快照里隐藏;配置留在磁盘上,平台回来时接着用
    // 有变化时广播 channels_platforms,设置页据此重新取整份快照。
    void sync_platforms();
    // 装卸、启停插件之后:把最新的命令表交给外部平台的连接程序。任意线程可调,表没变时不发。
    void sync_commands();

    // {"platforms":[平台快照...], "binds":{"qq":{扫码状态}, "weixin":{...}}, "settings":{"verbose":false}}
    nlohmann::json snapshot() const;
    // 回复发送方式(全局);与机主在 IM 里发 /verbose 是同一条写入路径。保存失败抛 std::runtime_error。
    void set_verbose(bool verbose);
    bool has_platform(const std::string& name) const;
    // 未知平台(含已被移除的插件平台)抛 std::invalid_argument。
    // 运行时对象在宿主存活期内不销毁:平台被移除后,还握着引用的调用方只会得到「尚未启动」。
    PlatformRuntime& platform(const std::string& name);

    // 扫码绑定(QQ、微信):同一时间只允许一个流程(重复发起抛 std::runtime_error,
    // 不支持扫码的平台抛 std::invalid_argument);二维码刷新与结果经 broadcast("channels_bind")
    // 推送,同时可用 bind_state() 查询。成功后保存凭据、设定机主(拿不到扫码人时打开 10 分钟窗口)
    // 并开启该平台。
    nlohmann::json start_bind(const std::string& platform);
    void cancel_bind(const std::string& platform);
    nlohmann::json bind_state(const std::string& platform) const;

    // 机主绑定:Telegram 返回一次性链接 {"link","expires_in_s"};飞书、钉钉、Discord、LINE 返回
    // 6 位绑定码 {"code","expires_in_s"},机主私聊机器人发送它即可。需要已连接且尚无机主。
    nlohmann::json owner_link(const std::string& platform);

    // 会话 id → 平台名;会话列表的 channel_bound 字段用它。
    std::map<std::string, std::string> bound_sessions() const;

    // send_to_group_chat 工具的入口:按会话找到所属平台的群聊代答绑定并发送。
    GroupSendResult send_to_group(const std::string& session_id, const std::string& text);

private:
    // spec 为空 = 平台已被移除(运行时已停,不出现在快照里)。
    struct Slot {
        std::unique_ptr<PlatformRuntime> runtime;
        const PlatformSpec* spec = nullptr;
    };
    std::unique_ptr<PlatformRuntime> make_runtime(const std::string& name);
    // 当前在用的运行时,按平台表的顺序。
    std::vector<PlatformRuntime*> active_runtimes() const;
    void release_across(const std::string& session_id, const std::string& taker_key, const std::string& label);
    void publish_all();
    void publish_bind(const nlohmann::json& state);
    void run_bind_flow(const std::string& platform, const BindRunner& runner,
                       const std::shared_ptr<std::atomic<bool>>& cancelled);
    void finish_bind(const std::string& platform, const BindOutcome& outcome,
                     const std::shared_ptr<std::atomic<bool>>& cancelled);

    std::filesystem::path root_;
    HostServices services_;
    std::mutex sync_mu_;      // 串行化 start / stop / sync_platforms
    bool started_ = false;    // 持 sync_mu_ 访问
    // 叶子锁:只保护 slots_ 的结构与 spec 字段,持有时不调用运行时。条目只增不删。
    mutable std::mutex slots_mu_;
    std::map<std::string, Slot> slots_;

    mutable std::mutex bind_mu_;
    nlohmann::json bind_state_ = {{"phase", "idle"}};  // 最近一次扫码流程的状态(带 platform)
    std::shared_ptr<std::atomic<bool>> bind_cancel_;
    acecode::JoiningThread bind_thread_;
    bool bind_running_ = false;
    // 平台运行时与扫码线程经它回调宿主;最后声明,析构时最先撤销(此时 stop() 已停掉它们)。
    LifetimeToken lifetime_;
};

} // namespace acecode::channels::core

#pragma once

// 官方插件目录的「新插件」提醒:daemon 启动时查一次目录,之后每轮随机隔 3~4 小时再查一次。
// 目录里出现以前没见过、本机也没装的插件名,就记为新插件;网页在侧栏「插件」、
// 设置「插件」和对应插件的图标右上角画红点,用户打开插件页即算看过。
//
// 状态存在 <data_dir>/plugins/catalog-news.json,同一数据目录下的各 daemon(桌面版每个
// 工作区一个)共用一份,读写走 utils/state_file 的跨进程锁:
// - known:见过的插件名,只增不删。拉取失败或目录为空时什么都不动,免得恢复后全部重新亮点。
// - unseen:还没被用户看过的新插件名(不在目录里了、或已经装上的,下次合并时去掉)。
// - workshop:建基线时的工坊地址,换了工坊就重新建基线。
// - checked_at_ms:最近一次真正联网检测成功的时间(墙上时间),多个 daemon 据此错开。
// 第一次成功拉到非空目录时整份记为 known、不亮点:升级上来的用户不会看到满屏红点。

#include "plugin_install/official_plugins.hpp"
#include "utils/joining_thread.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace acecode::plugins {

inline constexpr std::chrono::milliseconds kCatalogNewsMinInterval = std::chrono::hours(3);
inline constexpr std::chrono::milliseconds kCatalogNewsMaxInterval = std::chrono::hours(4);
// 联网失败(开机时网络还没好、工坊暂时不可用)隔这么久重试,不等 3~4 小时。
inline constexpr std::chrono::milliseconds kCatalogNewsRetryAfterFailure = std::chrono::minutes(30);
// 别的 daemon 刚在这段时间内查过,启动检测就不再联网(桌面版同时拉起几个工作区时只查一次)。
inline constexpr std::chrono::milliseconds kCatalogNewsStartupDedupe = std::chrono::minutes(1);

std::string catalog_news_path(const std::string& data_dir);

// 下一次检测的间隔:[3h, 4h] 内均匀分布,random_value 来自随机源。
std::chrono::milliseconds catalog_news_interval(std::uint64_t random_value);

// 纯函数,直接改 state(catalog-news.json 的内容),返回是否有变化。
// 把一次成功拉到的目录并进状态;checked_at_ms 有值时记为一次真正的联网检测。
bool merge_catalog_news(nlohmann::json& state, const OfficialCatalog& catalog,
                        std::optional<long long> checked_at_ms);
// 用户看过这些插件:从 unseen 去掉。
bool acknowledge_catalog_news(nlohmann::json& state, const std::vector<std::string>& names);
// unseen 名单(只留合法插件名,去重保序)。
std::vector<std::string> catalog_news_unseen(const nlohmann::json& state);
long long catalog_news_checked_at(const nlohmann::json& state);

// 文件读写。只读不联网;写失败返回 false / nullopt。
std::vector<std::string> read_catalog_news(const std::string& data_dir);
bool record_catalog_news(const std::string& data_dir, const OfficialCatalog& catalog,
                         std::optional<long long> checked_at_ms);
std::optional<std::vector<std::string>> acknowledge_catalog_news_file(const std::string& data_dir,
                                                                      const std::vector<std::string>& names);

struct CatalogNewsWatchHooks {
    std::function<std::string()> update_base;                           // 当前更新源(读配置)
    std::function<void(const std::vector<std::string>& unseen)> publish; // 未读名单变了:推给页面
    std::function<long long()> now_ms;                                  // 空 = 系统时钟
    std::function<std::uint64_t()> random;                              // 空 = 随机设备
    std::chrono::milliseconds tick = std::chrono::minutes(1);           // 后台线程多久看一次
};

// 后台检测:start() 后线程每分钟醒一次,到点就联网检测;每次醒来都把共用状态里的 unseen
// 与上次推给页面的比较,变了就推(别的 daemon 检测到的、别的窗口里看过的,一分钟内跟上)。
class CatalogNewsWatcher {
public:
    CatalogNewsWatcher(std::string data_dir,
                       std::shared_ptr<OfficialPluginCatalog> catalog,
                       CatalogNewsWatchHooks hooks);
    ~CatalogNewsWatcher();
    CatalogNewsWatcher(const CatalogNewsWatcher&) = delete;
    CatalogNewsWatcher& operator=(const CatalogNewsWatcher&) = delete;

    void start();
    // 停线程并等它结束;之后不再写盘、不再推送。
    void stop();
    // 一轮:到点就检测,然后推送变化。后台线程在用;测试直接调用。
    void tick();
    // 共用状态里的 unseen 与上次推给页面的不同就推。接口改了状态后也调它。
    void publish_if_changed();

    struct Shared;

private:
    std::shared_ptr<Shared> shared_;
    JoiningThread thread_;
};

} // namespace acecode::plugins

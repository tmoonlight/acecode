#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <string>

namespace acecode {

struct AppConfig;

// 消息通道的全局设置(config.json channels)。
// verbose:true = 每一步的回复都发到通道,false = 每轮只发最后一条。IM 里的 /verbose 与设置页
// 读写的是同一份。出站投影在会话事件回调里逐条读它,那里不能等配置锁,所以做成可复制的原子量。
struct ChannelsConfig {
    std::atomic<bool> verbose{false};

    ChannelsConfig() = default;
    ChannelsConfig(const ChannelsConfig& other) : verbose(other.verbose.load()) {}
    ChannelsConfig& operator=(const ChannelsConfig& other) {
        verbose.store(other.verbose.load());
        return *this;
    }
};

void load_channels_config_json(const nlohmann::json& j, ChannelsConfig& out);
nlohmann::json channels_config_to_json(const ChannelsConfig& cfg);

// 以下两个:路径为空 = <data_dir>/config.json;调用方独占持有 live 的配置锁。
// 读入手改过(或别的 daemon 写过)的 channels 段,其它段不动;文件读不出来时保持当前值。
void reload_channels_config(AppConfig& live, const std::string& config_path = {});
// 写盘并更新内存;写盘失败时内存保持原值。
bool save_channels_verbose(AppConfig& live, bool verbose, const std::string& config_path, std::string* error);

} // namespace acecode

// 覆盖 config.network(代理设置)的共用解析 src/base/config/network_config.cpp 与运行中
// 刷新(openspec enterprise-system-proxy):
//   1. save / load 往返;默认值不写 network 键
//   2. 非法 proxy_mode、manual 无地址时 load_config 失败(与抽出前一致)
//   3. 另一个 daemon 在设置页改了代理后,refresh_model_config_if_changed 把新值写进内存;
//      写坏的 network 段保持当前值
// 写临时 config.json,不碰用户 ~/.acecode。

#include <gtest/gtest.h>

#include "config/config.hpp"
#include "config/model_config_refresh.hpp"
#include "config/network_config.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

namespace {

class ConfigNetwork : public testing::Test {
protected:
    std::filesystem::path directory = std::filesystem::temp_directory_path() /
        ("acecode-network-cfg-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::path path = directory / "config.json";

    void SetUp() override { std::filesystem::create_directories(directory); }
    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(directory, ec);
    }
    void write(const nlohmann::json& j) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << j.dump(2);
    }
};

// 场景:默认配置写盘。期望:不出现 network 键(写入时省略默认值)。
TEST(NetworkConfigSection, DefaultsAreNotWritten) {
    nlohmann::json root = nlohmann::json::object();
    acecode::write_network_config(root, acecode::NetworkConfig{});
    EXPECT_FALSE(root.contains("network"));
}

// 场景:设置页保存了手动 SOCKS5 代理和绕过列表。
// 期望:写出的字段原样读回;未改的探测参数不写。
TEST(NetworkConfigSection, RoundTripsManualProxy) {
    acecode::NetworkConfig cfg;
    cfg.proxy_mode = "manual";
    cfg.proxy_url = "socks5://10.0.0.2:1080";
    cfg.proxy_no_proxy = ".corp";
    nlohmann::json root = nlohmann::json::object();
    acecode::write_network_config(root, cfg);
    EXPECT_FALSE(root["network"].contains("proxy_probe_enabled"));

    acecode::NetworkConfig loaded;
    std::string error;
    ASSERT_TRUE(acecode::read_network_config(root, loaded, error)) << error;
    EXPECT_EQ(loaded, cfg);
}

// 场景:手改出非法值。
// 期望:未知模式、manual 无地址都报错(load_config 据此失败,与抽出前行为相同);
// 探测超时越界只夹紧。
TEST(NetworkConfigSection, RejectsInvalidValues) {
    acecode::NetworkConfig cfg;
    std::string error;
    EXPECT_FALSE(acecode::read_network_config(
        {{"network", {{"proxy_mode", "system"}}}}, cfg, error));
    EXPECT_NE(error.find("proxy_mode"), std::string::npos);

    acecode::NetworkConfig manual;
    EXPECT_FALSE(acecode::read_network_config(
        {{"network", {{"proxy_mode", "manual"}}}}, manual, error));
    EXPECT_NE(error.find("proxy_url"), std::string::npos);

    acecode::NetworkConfig clamped;
    ASSERT_TRUE(acecode::read_network_config(
        {{"network", {{"proxy_probe_timeout_ms", 50}}}}, clamped, error)) << error;
    EXPECT_EQ(clamped.proxy_probe_timeout_ms, 200);
}

// 场景:Desktop 另一个工作区的 daemon 在设置页把代理改成手动,本 daemon 下一次发消息前
// 触发 refresh_model_config_if_changed。
// 期望:内存里的 network 跟上(调用方再交给代理解析器);之后 config.json 被写坏
// (manual 无地址)时保持上一次的有效值,不把进程带进「启动即失败」的配置。
TEST_F(ConfigNetwork, RefreshAppliesNetworkSectionAndKeepsLastValidOnError) {
    acecode::AppConfig cfg;
    write({{"network", {{"proxy_mode", "manual"}, {"proxy_url", "http://proxy.corp:8080"}}}});
    acecode::refresh_model_config_if_changed(cfg, path.string());
    EXPECT_EQ(cfg.network.proxy_mode, "manual");
    EXPECT_EQ(cfg.network.proxy_url, "http://proxy.corp:8080");

    write({{"network", {{"proxy_mode", "manual"}}}});
    acecode::refresh_model_config_if_changed(cfg, path.string());
    EXPECT_EQ(cfg.network.proxy_url, "http://proxy.corp:8080");

    write(nlohmann::json::object());
    acecode::refresh_model_config_if_changed(cfg, path.string());
    EXPECT_EQ(cfg.network, acecode::NetworkConfig{}) << "删掉 network 段要回到默认";
}

} // namespace

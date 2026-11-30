// 覆盖 src/base/network/proxy_auth.{hpp,cpp}(代理要求登录 / HTTP 407,openspec
// enterprise-system-proxy):凭据按代理 host:port 区分、407 识别、解析器自动带上保存的
// 凭据、登记 / 取消 / 等待,以及保存的账号被拒时立即删除(防止错误密码被反复发送
// 锁住域账号)。凭据存储全部用内存桩替换,不碰本机 Windows 凭据管理器。

#include <gtest/gtest.h>

#include "config/config.hpp"
#include "network/proxy_auth.hpp"
#include "network/proxy_resolver.hpp"

#include <curl/curl.h>

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <thread>

using namespace acecode::network;

namespace {

// 内存凭据存储 + 计数的界面通知,每个 TEST 一份,析构时恢复默认。
class ProxyAuthFixture : public ::testing::Test {
protected:
    std::mutex mu;
    std::map<std::string, ProxyCredential> saved;
    std::atomic<int> notifications{0};
    int delivered_to = 1;

    void SetUp() override {
        reset_proxy_auth_state_for_testing();
        ProxyCredentialStore store;
        store.load = [this](const std::string& key) -> std::optional<ProxyCredential> {
            std::lock_guard<std::mutex> lk(mu);
            const auto found = saved.find(key);
            if (found == saved.end()) return std::nullopt;
            return found->second;
        };
        store.save = [this](const std::string& key, const ProxyCredential& c, std::string*) {
            std::lock_guard<std::mutex> lk(mu);
            saved[key] = c;
            return true;
        };
        store.erase = [this](const std::string& key) {
            std::lock_guard<std::mutex> lk(mu);
            return saved.erase(key) > 0;
        };
        set_proxy_credential_store_for_testing(store);
        set_proxy_auth_listener([this](const ProxyAuthPending&) {
            ++notifications;
            return delivered_to;
        });
    }
    void TearDown() override {
        set_proxy_auth_listener(nullptr);
        set_proxy_credential_store_for_testing(std::nullopt);
        reset_proxy_auth_state_for_testing();
    }
    bool has_saved(const std::string& key) {
        std::lock_guard<std::mutex> lk(mu);
        return saved.count(key) > 0;
    }
};

} // namespace

// 场景:同一个代理可能以不同写法出现(带凭据、带路径、大小写、缺端口)。
// 期望:都归到同一个 host:port;缺端口按 scheme 默认;IPv6 保留方括号;解析不出返回空。
TEST(ProxyCredentialKey, NormalizesProxyAddresses) {
    EXPECT_EQ(proxy_credential_key("http://Proxy.Corp:8080"), "proxy.corp:8080");
    EXPECT_EQ(proxy_credential_key("http://alice:pw@proxy.corp:8080/"), "proxy.corp:8080");
    EXPECT_EQ(proxy_credential_key("proxy.corp:3128"), "proxy.corp:3128");
    EXPECT_EQ(proxy_credential_key("http://proxy.corp"), "proxy.corp:80");
    EXPECT_EQ(proxy_credential_key("socks5://s.corp"), "s.corp:1080");
    EXPECT_EQ(proxy_credential_key("http://[fd00::1]:8080"), "[fd00::1]:8080");
    EXPECT_EQ(proxy_credential_key("http://:8080"), "");
    EXPECT_EQ(proxy_credential_key("http://proxy:abc"), "");
}

// 场景:HTTP 目标拿到 407;HTTPS 目标的 CONNECT 被拒(实测内网报错原文
// "CONNECT tunnel failed, response 407",libcurl 响应码为 0)。
// 期望:三种信号都识别为代理要求登录;普通 403 / 连接失败不算。
TEST(ProxyAuthFailure, RecognizesHttpAndConnect407) {
    EXPECT_TRUE(is_proxy_auth_failure(407, 0, ""));
    EXPECT_TRUE(is_proxy_auth_failure(0, 407, ""));
    EXPECT_TRUE(is_proxy_auth_failure(0, 0, "CONNECT tunnel failed, response 407"));
    EXPECT_FALSE(is_proxy_auth_failure(403, 0, ""));
    EXPECT_FALSE(is_proxy_auth_failure(0, 0, "Couldn't connect to server"));
}

// 场景:用户在登录弹窗里为代理保存了账号,之后网页搜索与模型请求等都走同一个代理。
// 期望:只有 proxy_options_with_sign_in(网页搜索、保存时的验证)带上保存的凭据并标记
// stored_credential;普通的 options_for 不带 —— 其它调用点不识别 407,域密码改了之后会被
// 反复发送锁住账号,而且只走 Basic(明文发给代理)。地址里已写账号的不被覆盖。
TEST_F(ProxyAuthFixture, OnlySignInPathAttachesSavedCredential) {
    saved["proxy.corp:8080"] = {"alice", "secret"};
    acecode::NetworkConfig cfg;
    cfg.proxy_mode = "manual";
    cfg.proxy_url = "http://proxy.corp:8080";
    cfg.proxy_probe_enabled = false;
    proxy_resolver().init(cfg);
    const auto plain = proxy_options_for("https://www.so.com/");
    EXPECT_FALSE(plain.stored_credential);
    EXPECT_FALSE(plain.auth.has("https"));
    const auto signed_in = proxy_options_with_sign_in("https://www.so.com/");
    EXPECT_TRUE(signed_in.stored_credential);
    EXPECT_TRUE(signed_in.auth.has("https"));

    cfg.proxy_url = "http://bob:pw@proxy.corp:8080";
    proxy_resolver().init(cfg);
    const auto explicit_opts = proxy_options_with_sign_in("https://www.so.com/");
    EXPECT_FALSE(explicit_opts.stored_credential);
    EXPECT_TRUE(explicit_opts.auth.has("https"));
    proxy_resolver().init(acecode::NetworkConfig{});
}

// 场景:407 时把代理给出的认证方式写进日志和失败文本(内网排查只能拍照)。
// 期望:位掩码按安全程度从高到低列出名字;没有已知方式时为空。
TEST(ProxyAuthSchemes, NamesOfferedSchemes) {
    EXPECT_EQ(proxy_auth_scheme_names(CURLAUTH_BASIC | CURLAUTH_NTLM), "NTLM, Basic");
    EXPECT_EQ(proxy_auth_scheme_names(CURLAUTH_NEGOTIATE), "Negotiate");
    EXPECT_EQ(proxy_auth_scheme_names(0), "");
}

// 场景:一次搜索并发几个请求,全都撞到同一个代理的 407。
// 期望:只通知界面一次;等待信息记下代理与验证用的来源地址(不含路径和查询,搜索词在里面);
// delivered 反映有没有页面收到。
TEST_F(ProxyAuthFixture, ReportsOncePerProxyAndKeepsOnlyOrigin) {
    EXPECT_TRUE(report_proxy_auth_required("http://proxy.corp:8080",
                                           "https://www.so.com/s?q=secret", false));
    EXPECT_TRUE(report_proxy_auth_required("http://proxy.corp:8080",
                                           "https://api.example.com/v1", false));
    EXPECT_EQ(notifications.load(), 1);
    const auto pending = pending_proxy_auth();
    ASSERT_TRUE(pending.has_value());
    EXPECT_EQ(pending->key, "proxy.corp:8080");
    EXPECT_TRUE(pending->delivered);
    EXPECT_EQ(proxy_auth_probe_url("proxy.corp:8080"), "https://api.example.com/");
    EXPECT_EQ(proxy_auth_failure_count(), 2u);
}

// 场景:没有页面在线(TUI / headless,或桌面窗口都关了)。
// 期望:delivered 为 false,调用方据此不等待;页面之后打开时仍能经 GET 拿到等待项。
TEST_F(ProxyAuthFixture, UndeliveredPromptStaysPending) {
    delivered_to = 0;
    EXPECT_FALSE(report_proxy_auth_required("http://proxy.corp:8080", "https://a.test/", false));
    const auto pending = pending_proxy_auth();
    ASSERT_TRUE(pending.has_value());
    EXPECT_FALSE(pending->delivered);
}

// 场景:daemon 刚启动时地区探测先撞到 407,那时页面还没连上(未送达);页面连上后
// 用户发起搜索,又撞到 407。
// 期望:再推一次并标记已送达(搜索据此等待登录);送达后同一代理不再重复推。
// 回归:本机端到端实测时这里一直是「等待中但未送达」,搜索既不弹窗也不等。
TEST_F(ProxyAuthFixture, UndeliveredPromptIsRedeliveredOnNextFailure) {
    delivered_to = 0;
    EXPECT_FALSE(report_proxy_auth_required("http://proxy.corp:8080", "https://a.test/", false));
    delivered_to = 1;
    EXPECT_TRUE(report_proxy_auth_required("http://proxy.corp:8080", "https://b.test/", false));
    ASSERT_TRUE(pending_proxy_auth().has_value());
    EXPECT_TRUE(pending_proxy_auth()->delivered);
    EXPECT_TRUE(report_proxy_auth_required("http://proxy.corp:8080", "https://c.test/", false));
    EXPECT_EQ(notifications.load(), 2);
}

// 场景:保存的账号被代理拒绝(密码改了 / 输错)。
// 期望:立即删除保存的凭据(公司代理多对接域账号,错误密码反复发送会锁号),弹窗预填
// 用户名并标记 rejected。回归保护:不删除时每次搜索并发 3~4 个请求都会带着错密码。
TEST_F(ProxyAuthFixture, RejectedSavedCredentialIsErasedImmediately) {
    saved["proxy.corp:8080"] = {"alice", "old"};
    report_proxy_auth_required("http://proxy.corp:8080", "https://a.test/", true);
    EXPECT_FALSE(has_saved("proxy.corp:8080"));
    const auto pending = pending_proxy_auth();
    ASSERT_TRUE(pending.has_value());
    EXPECT_EQ(pending->username_hint, "alice");
    EXPECT_TRUE(pending->rejected_saved);
}

// 场景:用户点了「取消」。
// 期望:等待项清除,10 分钟内同一代理再 407 也不再弹窗(否则每次请求都弹);
// 正在等的搜索立即结束等待。
TEST_F(ProxyAuthFixture, DismissStopsPromptsAndWaiting) {
    report_proxy_auth_required("http://proxy.corp:8080", "https://a.test/", false);
    std::atomic<bool> waited_result{true};
    const auto since = proxy_auth_resolution_count();
    std::thread waiter([&waited_result, since] {
        waited_result = wait_for_proxy_credential("proxy.corp:8080", std::nullopt, since,
                                                  std::chrono::seconds(5), nullptr);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    dismiss_proxy_auth("proxy.corp:8080");
    waiter.join();
    EXPECT_FALSE(waited_result.load());
    EXPECT_FALSE(pending_proxy_auth().has_value());
    EXPECT_FALSE(report_proxy_auth_required("http://proxy.corp:8080", "https://a.test/", false));
    EXPECT_EQ(notifications.load(), 1);
}

// 场景:用户在本窗口的弹窗里登录成功(resolve),或在另一个工作区的窗口里保存
// (只在凭据存储里看得到变化)。
// 期望:两种情况等待都返回 true;等待开始前就已登录(在基准之后)也算;超时与 abort
// 返回 false。
TEST_F(ProxyAuthFixture, WaitEndsOnResolveOrCredentialChange) {
    report_proxy_auth_required("http://proxy.corp:8080", "https://a.test/", false);
    auto since = proxy_auth_resolution_count();
    std::thread resolver([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        resolve_proxy_auth("proxy.corp:8080");
    });
    EXPECT_TRUE(wait_for_proxy_credential("proxy.corp:8080", std::nullopt, since,
                                          std::chrono::seconds(5), nullptr));
    resolver.join();

    since = proxy_auth_resolution_count();
    resolve_proxy_auth("proxy.corp:8080");
    EXPECT_TRUE(wait_for_proxy_credential("proxy.corp:8080", std::nullopt, since,
                                          std::chrono::milliseconds(300), nullptr))
        << "等待开始前就登录了也不能错过";

    since = proxy_auth_resolution_count();
    std::thread other_window([this] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        std::lock_guard<std::mutex> lk(mu);
        saved["proxy.corp:8080"] = {"alice", "new"};
    });
    EXPECT_TRUE(wait_for_proxy_credential("proxy.corp:8080", std::nullopt, since,
                                          std::chrono::seconds(5), nullptr));
    other_window.join();

    EXPECT_FALSE(wait_for_proxy_credential("proxy.corp:8080", ProxyCredential{"alice", "new"},
                                           since, std::chrono::milliseconds(300), nullptr));
    std::atomic<bool> abort{true};
    EXPECT_FALSE(wait_for_proxy_credential("proxy.corp:8080", ProxyCredential{"alice", "new"},
                                           since, std::chrono::seconds(5), &abort));
}

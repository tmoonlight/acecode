// macOS:代理要求 Negotiate(Kerberos)认证时,用系统里当前登录的票据应答
// (src/base/network/proxy_auth.cpp 的 __APPLE__ 分支,libcurl 链接系统自带的 Kerberos
// 库,见 ports/krb5)。只在 macOS 编译。
//
// 构建机上没有 Kerberos 票据,所以这里守的是两件事:这份 libcurl 确实接上了系统的
// Kerberos 库;没有票据时请求很快以「代理要求登录」结束,并且不会把任何密码发出去。
// 真的拿票据过代理只能在有域环境的 Mac 上用 scripts/diagnostics/mac_proxy_probe.sh 验证。

#ifdef __APPLE__

#include <gtest/gtest.h>

#include "config/config.hpp"
#include "network/proxy_auth.hpp"
#include "network/proxy_resolver.hpp"

#include <cpr/cpr.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace acecode::network;

namespace {

// 只会说「请先登录」的代理:记下每个请求的头部,一律回 407 并列出给定的认证方式。
// 用裸套接字写,因为要原样看到 CONNECT 请求里带了什么认证头。
class SignInOnlyProxy {
public:
    explicit SignInOnlyProxy(std::vector<std::string> offers) : offers_(std::move(offers)) {
        listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
        int yes = 1;
        ::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ::bind(listener_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        ::listen(listener_, 16);
        socklen_t length = sizeof(addr);
        ::getsockname(listener_, reinterpret_cast<sockaddr*>(&addr), &length);
        port_ = ntohs(addr.sin_port);
        worker_ = std::thread([this] { serve(); });
    }
    ~SignInOnlyProxy() {
        stopping_ = true;
        if (worker_.joinable()) worker_.join();
        ::close(listener_);
    }

    int port() const { return port_; }
    std::vector<std::string> request_heads() {
        std::lock_guard<std::mutex> lock(mu_);
        return heads_;
    }

private:
    void serve() {
        while (!stopping_) {
            pollfd waiting{listener_, POLLIN, 0};
            if (::poll(&waiting, 1, 50) <= 0) continue;
            const int client = ::accept(listener_, nullptr, nullptr);
            if (client < 0) continue;
            timeval limit{2, 0};
            ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
            std::string head;
            char buffer[2048];
            while (head.find("\r\n\r\n") == std::string::npos && head.size() < 65536) {
                const ssize_t got = ::recv(client, buffer, sizeof(buffer), 0);
                if (got <= 0) break;
                head.append(buffer, static_cast<std::size_t>(got));
            }
            {
                std::lock_guard<std::mutex> lock(mu_);
                heads_.push_back(head);
            }
            std::string reply = "HTTP/1.1 407 Proxy Authentication Required\r\n";
            for (const auto& offer : offers_) reply += "Proxy-Authenticate: " + offer + "\r\n";
            reply += "Content-Length: 0\r\nConnection: close\r\n\r\n";
            ::send(client, reply.data(), reply.size(), 0);
            ::close(client);
        }
    }

    std::vector<std::string> offers_;
    int listener_ = -1;
    int port_ = 0;
    std::atomic<bool> stopping_{false};
    std::mutex mu_;
    std::vector<std::string> heads_;
    std::thread worker_;
};

std::string lowered(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// 空的内存凭据存储(不读本机为代理保存的账号)+ 记录界面通知。
class ProxyAuthMacFixture : public ::testing::Test {
protected:
    std::mutex mu;
    std::vector<ProxyAuthPending> prompts;

    void SetUp() override {
        reset_proxy_auth_state_for_testing();
        ProxyCredentialStore store;
        store.load = [](const std::string&) -> std::optional<ProxyCredential> {
            return std::nullopt;
        };
        store.save = [](const std::string&, const ProxyCredential&, std::string*) { return true; };
        store.erase = [](const std::string&) { return false; };
        set_proxy_credential_store_for_testing(store);
        set_proxy_auth_listener([this](const ProxyAuthPending& pending) {
            std::lock_guard<std::mutex> lock(mu);
            prompts.push_back(pending);
            return 1;
        });
    }
    void TearDown() override {
        set_proxy_auth_listener(nullptr);
        set_proxy_credential_store_for_testing(std::nullopt);
        reset_proxy_auth_state_for_testing();
        proxy_resolver().init(acecode::NetworkConfig{});
    }
};

} // namespace

// 场景:macOS 版的 libcurl 要链接系统自带的 Kerberos 库才能应答 Negotiate
// (根目录 vcpkg.json 里 curl 的 gssapi 特性 + ports/krb5 占位端口)。
// 期望:proxy_auth_uses_current_login() 为真。
// 回归:升级依赖基线或改动 vcpkg.json 时把这个特性弄丢,公司代理下的网页搜索会
// 悄悄退回 407 弹窗,而公司的 Kerberos 代理根本没有可填的密码。
TEST(ProxyAuthMac, LibcurlCanAnswerWithTheLoginTicket) {
    EXPECT_TRUE(proxy_auth_uses_current_login())
        << "libcurl 没带 GSS-API / SPNEGO:检查 vcpkg.json 里 curl 的 gssapi 特性和 ports/krb5";
}

// 场景:代理要求 Negotiate(同时也给了 Basic),而这台机器上没有 Kerberos 票据
// (没加入域的 Mac、票据过期)。分别发 https(CONNECT)和 http 目标。
// 期望:请求在几秒内以「代理要求登录」结束并登记弹窗(代理给出的方式里有 Negotiate);
// 整个过程中没有向代理发送 Basic 或 NTLM 的认证头 —— 没有保存的账号时不该有任何
// 密码类的东西发出去。10 秒是给慢构建机留的余量,正常是毫秒级。
TEST_F(ProxyAuthMacFixture, NegotiateChallengeWithoutTicketIsReportedAndSendsNoPassword) {
    SignInOnlyProxy proxy({"Negotiate", "Basic realm=\"corp\""});
    acecode::NetworkConfig cfg;
    cfg.proxy_mode = "manual";
    cfg.proxy_url = "http://127.0.0.1:" + std::to_string(proxy.port());
    cfg.proxy_probe_enabled = false;
    proxy_resolver().init(cfg);

    for (const std::string target : {"https://search.example.test/", "http://search.example.test/"}) {
        const ProxyOptions options = proxy_options_with_sign_in(target);
        ASSERT_FALSE(options.stored_credential);
        cpr::Session session;
        session.SetUrl(cpr::Url{target});
        session.SetTimeout(cpr::Timeout{15000});
        apply_proxy_options(session, options);
        const auto started = std::chrono::steady_clock::now();
        const cpr::Response response = session.Get();
        const auto elapsed = std::chrono::steady_clock::now() - started;
        EXPECT_TRUE(note_proxy_auth_result(session, options, response))
            << target << " status=" << response.status_code << " error=" << response.error.message;
        EXPECT_LT(elapsed, std::chrono::seconds(10)) << target;
    }

    const auto heads = proxy.request_heads();
    EXPECT_FALSE(heads.empty());
    for (const auto& head : heads) {
        const std::string text = lowered(head);
        EXPECT_EQ(text.find("proxy-authorization: basic"), std::string::npos) << head;
        EXPECT_EQ(text.find("proxy-authorization: ntlm"), std::string::npos) << head;
    }

    std::lock_guard<std::mutex> lock(mu);
    ASSERT_FALSE(prompts.empty());
    EXPECT_NE(prompts.front().offered.find("Negotiate"), std::string::npos);
}

#endif // __APPLE__

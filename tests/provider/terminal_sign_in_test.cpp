// 终端里登录 ACECode 账号(/login、acecode login、acecode daemon pair 共用),以及没有系统凭据库时登录存在哪里。
// 账号服务由脚本代答,不联网;凭据只写临时目录。
#include "provider/auth/desktop_account.hpp"
#include "provider/auth/desktop_credentials.hpp"
#include "provider/auth/terminal_sign_in.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "utils/paths.hpp"
#include "utils/token.hpp"
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <vector>

namespace acecode {
namespace {
using Json = nlohmann::json;

// 登录存在临时数据目录的文件里,和没有系统凭据库的服务器一样。
class TerminalSignIn : public testing::Test {
protected:
    acecode_test::MemoryTestHome home{"terminal-sign-in"};
    std::filesystem::path file = home.root() / ".acecode" / "account-login.json";
    std::string access, refresh, good = "right-code", challenge;
    std::vector<std::string> paths, opened;
    Json models = Json::array({{{"id", "aurora"}}, {{"id", "gpt-6-luna"}}});
    bool online = true;
    int renewals = 0, replays = 0;

    DesktopAccount::Reply serve(const std::string& path, const Json& body, const std::string& token) {
        paths.push_back(path);
        if (!online) return {0, {}};
        if (path == "token") {
            if (body["grant_type"] == "authorization_code") {
                EXPECT_EQ(body["redirect_uri"], "urn:acecode:terminal");
                challenge = DesktopAccount::challenge(body["code_verifier"].get<std::string>());
                if (body["code"] != good) return {401, {{"error", "invalid_grant"}}};
            } else {
                if (body["refresh_token"] != refresh) { ++replays; return {401, {}}; }
                ++renewals;
            }
            access = "acd_" + generate_auth_token();
            refresh = "acr_" + generate_auth_token();
            return {200, {{"access_token", access}, {"refresh_token", refresh}, {"expires_in", 1296000}}};
        }
        if (path == "revoke") { access.clear(); refresh.clear(); return {204, {}}; }
        if (token != access || access.empty()) return {401, {}};
        if (path == "relay") return {200, {{"pass", "pass"}, {"expires_in", 1000}}};
        return {200, {{"account", {{"id", 8}, {"username", "ace"}, {"wallet_balance", 100}}},
                      {"models", models}, {"images", Json::object()}}};
    }
    // 一个 ACECode 进程。
    std::shared_ptr<DesktopAccount> process() {
        auto account = std::make_shared<DesktopAccount>(0,
            [this](const std::string& path, const Json& body, const std::string& token) { return serve(path, body, token); });
        account->use_catalog_cache((home.root() / "models.json").string());
        account->share_access(load_desktop_access, save_desktop_access);
        return account;
    }
    std::ostringstream out;
    SignInTerminal terminal(std::vector<std::string> lines) {
        return {out, false, [lines = std::move(lines), next = size_t{0}]() mutable -> std::optional<std::string> {
            return next < lines.size() ? std::optional<std::string>(lines[next++]) : std::nullopt;
        }, [this](const std::string& url) { opened.push_back(url); }};
    }
    std::string stored() const {
        std::ifstream in(file, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }
};

// 场景:服务器上第一次登录:先粘错,再带着空格和换行粘对。
// 期望:网址只给一次、同时交给本机浏览器,校验值对得上;登录后说出账号和模型数,屏幕上没有令牌;
//       登录存在只有本人可读的文件里,另一个进程不联网就有模型。
// 回归:终端登录只换到「只能连手机」的令牌,扫码能连、模型一个也没有。
TEST_F(TerminalSignIn, BringsTheModelsOfTheAccount) {
    auto account = process();
    ASSERT_TRUE(sign_in(*account, terminal({"wrong", "  right-code\r\n"})));
    ASSERT_EQ(opened.size(), 1u);
    EXPECT_NE(opened[0].find("client_id=acecode-terminal"), std::string::npos);
    EXPECT_NE(opened[0].find("code_challenge=" + challenge), std::string::npos);
    EXPECT_EQ(out.str().find(opened[0]), out.str().rfind(opened[0]));
    EXPECT_NE(out.str().find(u8"授权码不对"), std::string::npos);
    EXPECT_NE(out.str().find(u8"已登录 ace，可用模型 2"), std::string::npos);
    EXPECT_EQ(out.str().find("ac_"), std::string::npos);
    EXPECT_EQ(out.str().find(refresh), std::string::npos);
    EXPECT_EQ(out.str().find(access), std::string::npos);
    EXPECT_NE(stored().find(refresh), std::string::npos);
#ifndef _WIN32
    EXPECT_EQ(std::filesystem::status(file).permissions() & std::filesystem::perms::all,
              std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
#endif

    online = false;
    auto other = process();
    other->restore();
    ASSERT_TRUE(other->catalog());
    EXPECT_EQ(other->catalog()->profiles.size(), 2u);
}

// 场景:没登录时直接回车、输入结束;账号服务断了一会儿又好了,把同一个授权码再粘一次。
// 期望:前两种就是取消,不留下登录;断网时说的是连不上而不是授权码不对,恢复后用原来的网址和授权码就能登录。
TEST_F(TerminalSignIn, CancelsAndOutlastsAnOutage) {
    EXPECT_FALSE(sign_in(*process(), terminal({""})));
    EXPECT_FALSE(sign_in(*process(), terminal({})));
    EXPECT_FALSE(std::filesystem::exists(file));
    EXPECT_TRUE(paths.empty());

    auto account = process();
    online = false;
    SignInTerminal flaky{out, false, [this, tries = 0]() mutable -> std::optional<std::string> {
        online = tries++ > 0;
        return good;
    }};
    out.str("");
    EXPECT_TRUE(sign_in(*account, flaky));
    EXPECT_NE(out.str().find(u8"连不上账号服务"), std::string::npos);
    EXPECT_EQ(out.str().find(u8"授权码不对"), std::string::npos);
}

// 场景:已经登录过,再开几个进程各自同步、发请求,像后台加上反复打开的终端。
// 期望:都用同一个访问令牌,谁也不去续期;访问令牌被服务端作废后只续一次,另一个进程接着用新的。
// 回归:每个进程启动都续一次,把别的进程手里的令牌作废;续到一半被关掉就整台设备登出。
TEST_F(TerminalSignIn, ProcessesShareTheAccessToken) {
    ASSERT_TRUE(sign_in(*process(), terminal({good})));
    auto daemon = process(), window = process();
    for (const auto& account : {daemon, window}) EXPECT_EQ(account->command("refresh")["account"]["id"], 8);
    EXPECT_EQ(daemon->catalog()->access_token({}).value, access);
    EXPECT_EQ(window->catalog()->access_token({}).value, access);
    EXPECT_EQ(renewals, 0);

    const auto old = access;
    access = "acd_" + generate_auth_token();
    EXPECT_EQ(window->catalog()->access_token(old).value, access);
    EXPECT_EQ(daemon->catalog()->access_token(old).value, access);
    EXPECT_EQ(renewals, 1);
    EXPECT_EQ(replays, 0);
    EXPECT_EQ(daemon->relay_pass("pc", 1000).value, "pass");
}

// 场景:后台先启动、没人登录;之后在终端里登录,再退出登录。
// 期望:没登录时后台的同步不联网;下一次同步就接上登录、有模型和手机凭证;退出后文件删掉,后台再同步时也跟着登出。
// 回归:没有登录的进程不接手别的进程后来完成的登录,要重启后台。
TEST_F(TerminalSignIn, TheDaemonFollowsTheTerminal) {
    auto daemon = process();
    daemon->command("refresh");
    EXPECT_TRUE(paths.empty());
    EXPECT_FALSE(daemon->relay_pass("pc", 1).signed_in);

    ASSERT_TRUE(sign_in(*process(), terminal({good})));
    daemon->command("refresh");
    ASSERT_TRUE(daemon->catalog());
    EXPECT_EQ(daemon->relay_pass("pc", 1000).value, "pass");

    EXPECT_TRUE(sign_out(*process(), terminal({})));
    EXPECT_FALSE(std::filesystem::exists(file));
    daemon->command("refresh");
    EXPECT_FALSE(daemon->catalog());
    EXPECT_FALSE(daemon->relay_pass("pc", 2000).signed_in);
    EXPECT_TRUE(sign_out(*process(), terminal({})));
    EXPECT_NE(out.str().find(u8"没有登录。"), std::string::npos);
}

// 场景:连不上账号服务时退出登录。
// 期望:不能说成已退出,登录还在;恢复后能退。
TEST_F(TerminalSignIn, SignOutNeedsTheService) {
    ASSERT_TRUE(sign_in(*process(), terminal({good})));
    std::filesystem::remove(home.root() / "models.json");
    online = false;
    EXPECT_FALSE(sign_out(*process(), terminal({})));
    EXPECT_TRUE(std::filesystem::exists(file));
    online = true;
    EXPECT_TRUE(sign_out(*process(), terminal({})));
    EXPECT_TRUE(refresh.empty());
}

// 场景:登录文件被写坏。
// 期望:当作没登录,能重新登录。
TEST_F(TerminalSignIn, ADamagedFileIsNoLogin) {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << "{\"refresh\":";
    EXPECT_EQ(load_desktop_refresh(), "");
    EXPECT_TRUE(sign_in(*process(), terminal({good})));
    EXPECT_EQ(load_desktop_refresh(), refresh);
}
} // namespace
} // namespace acecode

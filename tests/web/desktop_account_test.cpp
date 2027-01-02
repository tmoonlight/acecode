#include "web/desktop_account_callback.hpp"
#include "provider/auth/desktop_account.hpp"
#include "web/handlers/image_generation_handler.hpp"
#include "web/handlers/models_handler.hpp"
#include "config/saved_models_revision.hpp"
#include "tool/image_generate/image_generation_policy.hpp"
#include "provider/openai_responses_provider.hpp"
#include "provider/provider_factory.hpp"
#include "provider/vision_capability.hpp"
#include "session_host/session_model_resolution.hpp"
#include "session_host/session_registry.hpp"
#include "permissions/permissions.hpp"
#include "session/session_manager.hpp"
#include "session/session_storage.hpp"
#include "tool/tool_executor.hpp"
#include "utils/token.hpp"
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <shared_mutex>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace acecode::web {
namespace {
using Json = nlohmann::json;

TEST(DesktopAccount, SuccessfulCallbackOffersCloseAndManualFallback) {
    auto page = desktop_account_callback_response(true);
    EXPECT_EQ(page.code, 200);
    EXPECT_EQ(page.get_header_value("Content-Type"), "text/html; charset=utf-8");
    EXPECT_EQ(page.get_header_value("Cache-Control"), "no-store");
    EXPECT_EQ(page.get_header_value("Referrer-Policy"), "no-referrer");
    EXPECT_NE(page.body.find("登录成功"), std::string::npos);
    EXPECT_NE(page.body.find("返回 ACECode"), std::string::npos);
    EXPECT_NE(page.body.find("关闭此页面</button>"), std::string::npos);
    EXPECT_NE(page.body.find("window.close()"), std::string::npos);
    EXPECT_NE(page.body.find("手动关闭"), std::string::npos);

    // If the CSP and markup drift apart, the browser silently disables the button.
    const auto& policy = page.get_header_value("Content-Security-Policy");
    EXPECT_NE(policy.find("default-src 'none'"), std::string::npos);
    const std::string prefix = "script-src 'nonce-";
    const auto start = policy.find(prefix);
    ASSERT_NE(start, std::string::npos);
    const auto value = start + prefix.size();
    const auto end = policy.find('\'', value);
    ASSERT_NE(end, std::string::npos);
    ASSERT_GT(end, value);
    const auto nonce = policy.substr(value, end - value);
    EXPECT_NE(page.body.find("<script nonce=\"" + nonce + "\""), std::string::npos);
    EXPECT_NE(page.body.find("<style nonce=\"" + nonce + "\""), std::string::npos);
    EXPECT_NE(policy.find("style-src 'nonce-" + nonce + "'"), std::string::npos);
    EXPECT_EQ(desktop_account_callback_response(true).body.find(nonce), std::string::npos);
}

TEST(DesktopAccount, UnfinishedCallbackKeepsPlainRetryMessage) {
    auto page = desktop_account_callback_response(false);
    EXPECT_EQ(page.code, 400);
    EXPECT_EQ(page.get_header_value("Content-Type"), "text/plain; charset=utf-8");
    EXPECT_EQ(page.get_header_value("Cache-Control"), "no-store");
    EXPECT_EQ(page.get_header_value("Referrer-Policy"), "no-referrer");
    EXPECT_EQ(page.body, "登录未完成，请返回 ACECode 重试。");
}

TEST(DesktopAccount, PKCEAndProtectedAccountLifecycle) {
    EXPECT_EQ(DesktopAccount::challenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk"),
              "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
    struct Fixture {
        std::string vault, url, refresh, access;
        bool online = true;
        int revokes = 0;
    };
    // The injected transport and test own one fake server state.
    auto f = std::make_shared<Fixture>();
    auto request = [f](const std::string& path, const Json& body, const std::string& token)
        -> DesktopAccount::Reply {
        if (!f->online) return {503, {}};
        if (path == "probe") return {200, {{"desktop", 1}}};
        if (path == "token") {
            if (body["grant_type"] == "authorization_code") {
                EXPECT_NE(f->url.find(DesktopAccount::challenge(body.at("code_verifier").get<std::string>())), std::string::npos);
            } else {
                EXPECT_EQ(body["refresh_token"], f->refresh);
            }
            f->access = "acd_" + generate_auth_token();
            f->refresh = "acr_" + generate_auth_token();
            return {200, {{"access_token", f->access}, {"refresh_token", f->refresh}}};
        }
        if (path == "revoke") {
            ++f->revokes;
            return {204, {}};
        }
        EXPECT_EQ(token, f->access);
        return {200, {{"account", {{"id", 8}, {"username", "demo"}, {"wallet_balance", 100}}},
            {"models", Json::array({{{"id", "aurora"}, {"input_multiplier", 1.0}}})},
            {"images", {{"acemodel-image", "acemodel-image"}}}}};
    };
    auto fixture = [&] {
        return std::make_shared<DesktopAccount>(15433, request, [f]{ return f->vault; },
            [f](const std::string& s) { f->vault = s; return true; }, nullptr);
    };
    auto account = fixture();
    f->online = false;
    EXPECT_FALSE(account->command("sync")["available"].get<bool>());
    EXPECT_FALSE(account->command("login").contains("url"));
    f->online = true;
    EXPECT_TRUE(account->command("sync")["available"].get<bool>());
    f->url = account->command("login").at("url");
    auto state = f->url.substr(f->url.find("&state=") + 7, 43);
    EXPECT_FALSE(account->callback("wrong", "code"));
    ASSERT_TRUE(account->callback(state, "code"));
    EXPECT_FALSE(account->callback(state, "code"));
    auto status = account->command("status").dump();
    EXPECT_EQ(status.find(f->refresh), std::string::npos);
    EXPECT_EQ(status.find(f->access), std::string::npos);
    AppConfig cfg;
    publish_desktop_catalog(cfg, account->catalog());
    auto list = list_desktop_models(cfg);
    ASSERT_EQ(list.size(), 1u);
    EXPECT_FALSE(list[0].contains("api_key"));
    EXPECT_EQ(list[0]["input_multiplier"], 1.0);
    EXPECT_TRUE(list_models(cfg).empty());
    SessionRegistryDeps deps;
    deps.config = &cfg;
    auto target = session_model_detail::resolve_target_for_name(deps, list[0]["name"].get<std::string>());
    ASSERT_TRUE(target.profile);
    EXPECT_EQ(target.state.model, "aurora");
    EXPECT_EQ(target.config->default_model_name, target.profile->name);
    EXPECT_TRUE(cfg.default_model_name.empty());
    EXPECT_TRUE(cfg.saved_models.empty());
    auto profile = find_model_by_name(cfg, list[0]["name"].get<std::string>());
    ASSERT_TRUE(profile.has_value());
    EXPECT_TRUE(profile->api_key.empty());
    EXPECT_TRUE(create_provider_from_entry(*profile, &cfg));
    profile->base_url = "https://example.invalid";
    EXPECT_FALSE(create_provider_from_entry(*profile, &cfg));
    auto endpoint = image_generation::resolve_endpoint(cfg);
    ASSERT_TRUE(endpoint.account);
    EXPECT_EQ(endpoint.account->access_token({}).value, f->access);
    EXPECT_EQ(image_generation_settings(cfg)["source"], "account");
    auto manual = cfg;
    std::string error;
    ASSERT_TRUE(apply_image_generation_settings(manual, {{"source", "inline"}}, error));
    EXPECT_EQ(image_generation_settings(manual)["source"], "inline");
    cfg.image_generation.enabled = false;
    EXPECT_FALSE(image_generation::resolve_endpoint(cfg).ok);
    cfg.image_generation.enabled = true;
    cfg.image_generation.api_key = "personal";
    EXPECT_FALSE(image_generation::resolve_endpoint(cfg).account);
    auto previous = f->refresh;
    account = fixture();
    EXPECT_TRUE(endpoint.account->access_token({}).value.empty());
    EXPECT_EQ(account->command("sync")["account"]["id"], 8);
    EXPECT_NE(previous, f->refresh);
    f->online = false;
    EXPECT_EQ(account->command("sync")["account"]["id"], 8);
    f->online = true;
    auto old = account->catalog();
    EXPECT_TRUE(account->command("logout")["account"].is_null());
    EXPECT_TRUE(old->access_token({}).value.empty());
    EXPECT_TRUE(f->vault.empty());
    EXPECT_EQ(f->revokes, 1);
    publish_desktop_catalog(cfg, account->catalog());
    EXPECT_FALSE(session_model_detail::resolve_target_for_name(deps, target.state.name).profile);
}

// 假账号服务,规则与正式服务一致:一台设备同时只有一对有效令牌;每次续期两个都换;
// 用过的刷新令牌再发一次(重放)就吊销整台设备。vault 是系统凭据库,同一用户的
// 所有 ACECode 进程共用它。
struct FakeAccountService {
    std::string vault, refresh, access;
    Json models = Json::array({{{"id", "aurora"}}});
    std::vector<std::string> spent;
    std::int64_t uid = 8;
    bool online = true, device = true;
    bool profile_refused = false;  // 资料接口对任何令牌都回 401(钱包密钥被停用等)
    int renewals = 0, replays = 0, profiles = 0;
    int lifetime_seconds = 900, revokes = 0;
    bool readable = true, lock_available = true;
    DesktopAccount::Clock::time_point now{};

    void sign_in(std::int64_t user) {
        uid = user;
        device = true;
        spent.clear();
        vault = refresh = "acr_" + generate_auth_token();
        access.clear();
    }
    DesktopAccount::Reply handle(const std::string& path, const Json& body, const std::string& token) {
        if (!online) return {0, {}};
        if (path == "probe") return {200, {{"desktop", 1}}};
        if (path == "revoke") {
            ++revokes;
            if (body.value("refresh_token", "") == refresh) device = false;
            return {204, {}};
        }
        if (path == "token") {
            const auto sent = body.value("refresh_token", "");
            if (!device || sent != refresh) {
                if (std::find(spent.begin(), spent.end(), sent) != spent.end()) {
                    ++replays;
                    device = false;
                }
                return {401, {{"error", "invalid_grant"}}};
            }
            spent.push_back(refresh);
            ++renewals;
            access = "acd_" + generate_auth_token();
            refresh = "acr_" + generate_auth_token();
            return {200, {{"access_token", access}, {"refresh_token", refresh},
                          {"expires_in", lifetime_seconds}}};
        }
        ++profiles;
        if (profile_refused || !device || token != access) {
            return {401, {{"error", "desktop authorization expired"}}};
        }
        return {200, {{"account", {{"id", uid}, {"username", "demo"}, {"wallet_balance", 100}}},
            {"models", models}, {"images", Json::object()}}};
    }
};

// 一个 ACECode 进程里的账号对象;多个对象共用同一个假服务和凭据库即模拟多个进程。
std::shared_ptr<DesktopAccount> process(const std::shared_ptr<FakeAccountService>& service) {
    return std::make_shared<DesktopAccount>(15433,
        [service](const std::string& path, const Json& body, const std::string& token) {
            return service->handle(path, body, token);
        },
        [service]() -> std::optional<std::string> {
            if (!service->readable) return std::nullopt;
            return service->vault;
        },
        [service](const std::string& value) { service->vault = value; return true; },
        [service]() -> std::shared_ptr<void> {
            return service->lock_available ? service : nullptr;
        },
        [service] { return service->now; });
}

// 场景:手机中继来问凭证:没登录、刚恢复还没核对身份、正常、到期一半、服务不通、令牌过期、换账号、退出登录。
// 期望:凭证按电脑编号换取并缓存,到一半才换新的,换不到时旧的用到到期为止;
// 全程不续期、不登出,也不把令牌带进凭证;换账号后旧凭证立刻不再给出。
TEST(DesktopAccount, RelayPassUsesTheLoginWithoutTouchingIt) {
    auto service = std::make_shared<FakeAccountService>();
    int asked = 0;
    bool reachable = true, blocked = false;
    std::string sent;
    auto account = std::make_shared<DesktopAccount>(15433,
        [&, service](const std::string& path, const Json& body, const std::string& token) -> DesktopAccount::Reply {
            if (path != "relay") return service->handle(path, body, token);
            ++asked;
            sent = token;
            if (!reachable) return {0, {}};
            if (token != service->access) return {401, {}};
            if (blocked) return {403, {{"error", "blocked"}, {"until", 9000}}};
            return {200, {{"pass", body.at("host").get<std::string>() + "#" + std::to_string(asked)}, {"expires_in", 1000}}};
        },
        [service]() -> std::optional<std::string> { return service->vault; },
        [service](const std::string& value) { service->vault = value; return true; },
        nullptr, [service] { return service->now; });

    EXPECT_FALSE(account->relay_pass("pc", 0).signed_in);
    EXPECT_EQ(asked, 0);
    service->sign_in(8);
    service->online = false;
    account->command("sync");
    EXPECT_TRUE(account->relay_pass("pc", 0).value.empty());
    EXPECT_EQ(asked, 0);
    service->online = true;
    account->command("sync");
    const int renewals = service->renewals;

    EXPECT_EQ(account->relay_pass("pc", 1000).value, "pc#1");
    EXPECT_EQ(sent, service->access);
    EXPECT_EQ(account->relay_pass("pc", 1499).value, "pc#1");
    EXPECT_EQ(asked, 1);
    EXPECT_EQ(account->relay_pass("pc", 1500).value, "pc#2");
    // 不通时每五分钟试一次,旧凭证用到到期。
    reachable = false;
    EXPECT_EQ(account->relay_pass("pc", 2000).value, "pc#2");
    EXPECT_EQ(account->relay_pass("pc", 2299).value, "pc#2");
    EXPECT_EQ(asked, 3);
    EXPECT_EQ(account->relay_pass("pc", 2499).value, "pc#2");
    const auto late = account->relay_pass("pc", 2500);
    EXPECT_TRUE(late.signed_in && late.value.empty());
    EXPECT_EQ(asked, 4);
    reachable = true;
    EXPECT_EQ(account->relay_pass("pc", 2799).value, "pc#5");
    // 换了编号(重置配对)要重新取。
    EXPECT_EQ(account->relay_pass("other", 2800).value, "other#6");

    // 访问令牌过期:等页面同步去续,自己不续。
    service->now += std::chrono::hours(2);
    EXPECT_EQ(account->relay_pass("other", 3400).value, "other#6");
    EXPECT_EQ(asked, 6);
    EXPECT_EQ(service->renewals, renewals);
    EXPECT_EQ(service->revokes, 0);
    EXPECT_FALSE(service->vault.empty());
    account->command("sync");
    EXPECT_EQ(account->relay_pass("other", 3401).value, "other#7");

    // 别的进程换成了另一个账号:同步之后旧账号的凭证不再给出。
    service->sign_in(9);
    service->now += std::chrono::hours(2);
    account->command("sync");
    EXPECT_EQ(account->relay_pass("other", 3402).value, "other#8");

    // 管理员停用了这个账号:不再给凭证,说明到什么时候;恢复后一分钟内换到新的。
    blocked = true;
    const auto out = account->relay_pass("other", 3902);
    EXPECT_TRUE(out.signed_in && out.value.empty());
    EXPECT_EQ(out.blocked, 9000);
    blocked = false;
    EXPECT_EQ(account->relay_pass("other", 3961).blocked, 9000);
    const auto back = account->relay_pass("other", 3962);
    EXPECT_TRUE(back.value == "other#10" && !back.blocked);
    account->command("logout");
    EXPECT_FALSE(account->relay_pass("other", 3963).signed_in);
    EXPECT_EQ(asked, 10);
}

TEST(DesktopAccount, ManagedGptChatDefaultsAreScopedToTheAccountCatalog) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    service->models = Json::array({
        {{"id", "gpt-6-luna"}, {"vision", false}},
        {{"id", "GPT-5.6-sol"}, {"reasoning", {{"supported_efforts", {"invalid"}}}}},
        {{"id", "gpt-5.5"}},
        {{"id", "gpt-daybreak-blue-latest"}},
        {{"id", "gpt-reserve"}},
        {{"id", "gpt-image-2"}},
        {{"id", "other-gpt-6"}},
    });
    auto account = process(service);
    ASSERT_EQ(account->command("sync")["account"]["id"], 8);
    AppConfig cfg;
    ModelProfile manual;
    manual.name = "custom";
    manual.provider = "openai";
    manual.model = "gpt-6-luna";
    manual.base_url = DesktopCatalog::endpoint;
    cfg.saved_models.push_back(manual);
    publish_desktop_catalog(cfg, account->catalog());
    const auto list = list_desktop_models(cfg);
    ASSERT_EQ(list.size(), service->models.size());
    for (const auto& row : list) {
        const auto id = row.at("model").get<std::string>();
        SCOPED_TRACE(id);
        if (id == "gpt-image-2" || id == "other-gpt-6") {
            EXPECT_EQ(row.at("capabilities"), Json::array({"tool_use"}));
            EXPECT_FALSE(row.contains("reasoning"));
            continue;
        }
        EXPECT_EQ(row.at("capabilities"), Json::array({"tool_use", "vision", "reasoning"}));
        ASSERT_TRUE(row.contains("reasoning"));
        const auto& reasoning = row.at("reasoning");
        EXPECT_EQ(reasoning.at("supported"), true);
        EXPECT_EQ(reasoning.at("default_enabled"), true);
        auto levels = Json::array({"low", "medium", "high", "xhigh"});
        if (id != "gpt-5.5" && id != "gpt-reserve") levels.push_back("max");
        EXPECT_EQ(reasoning.at("supported_efforts"), levels);
        EXPECT_FALSE(reasoning.contains("default_effort"));
    }
    ASSERT_EQ(cfg.saved_models.size(), 1u);
    EXPECT_TRUE(model_profiles_equal(cfg.saved_models.front(), manual));
}

TEST(DesktopAccount, ManagedVisionRoutingRespectsUserChoiceAndAccountRefresh) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    service->models = Json::array({{{"id", "unknown-input"}, {"vision", false}}});
    auto account = process(service);
    AppConfig cfg;
    SessionRegistryDeps deps;
    deps.config = &cfg;
    const auto sync = [&] {
        ASSERT_EQ(account->command("sync")["account"]["id"], 8);
        publish_desktop_catalog(cfg, account->catalog());
        ASSERT_TRUE(cfg.saved_models.empty());
    };
    const auto expect_direct = [&](bool direct) {
        const auto target = session_model_detail::resolve_target_for_name(
            deps, "(acecode:8) unknown-input");
        ASSERT_TRUE(target.profile);
        EXPECT_FALSE(model_profile_has_vision(*target.profile));
        const auto provider = create_provider_from_entry(*target.profile, target.config.get());
        ASSERT_TRUE(provider);
        EXPECT_EQ(provider->supports_vision(), direct);
    };
    sync();
    EXPECT_TRUE(runtime_vision_profiles(cfg).empty());
    expect_direct(true);
    service->models.push_back({{"id", "known-visual"}, {"vision", true}});
    sync();
    ASSERT_EQ(runtime_vision_profiles(cfg).size(), 1u);
    expect_direct(false);
    publish_vision_subagent_enabled(cfg, false);
    sync();
    expect_direct(true);
    publish_vision_subagent_enabled(cfg, true);
    expect_direct(false);
}

TEST(DesktopAccount, ManagedGptUsesServerEffortsAndValidatesSessionChoices) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    service->models = Json::array({{{"id", "gpt-6-sol"}, {"reasoning", {
        {"supported_efforts", {"low", "high"}}, {"default_effort", "low"}}}}});
    auto account = process(service);
    ASSERT_EQ(account->command("sync")["account"]["id"], 8);
    AppConfig cfg;
    publish_desktop_catalog(cfg, account->catalog());
    SessionRegistryDeps deps;
    deps.config = &cfg;
    const std::string name = "(acecode:8) gpt-6-sol";
    using session_model_detail::resolve_target_for_name;
    EXPECT_THROW(resolve_target_for_name(deps, name, "max", true), SessionReasoningValidationError);
    const auto chosen = resolve_target_for_name(deps, name, "high", true);
    ASSERT_TRUE(chosen.profile);
    auto provider = std::dynamic_pointer_cast<OpenAiResponsesProvider>(
        create_provider_from_entry(*chosen.profile, chosen.config.get()));
    ASSERT_TRUE(provider);
    EXPECT_TRUE(provider->supports_vision());
    ASSERT_TRUE(provider->request_options().reasoning);
    EXPECT_EQ(provider->request_options().reasoning->effort, "high");
    const auto original = resolve_target_for_name(deps, name);
    ASSERT_TRUE(original.state.reasoning);
    EXPECT_EQ(original.state.reasoning->default_effort, "low");
    EXPECT_FALSE(original.state.reasoning->effort);

    // A refresh without a declaration should restore the GPT menu for this account.
    service->models[0].erase("reasoning");
    ASSERT_EQ(account->command("sync")["account"]["id"], 8);
    publish_desktop_catalog(cfg, account->catalog());
    const auto refreshed = resolve_target_for_name(deps, name, "max", true);
    EXPECT_EQ(model_state_to_json(refreshed.state).at("reasoning_effort"), "max");
    ASSERT_TRUE(refreshed.state.reasoning);
    EXPECT_FALSE(refreshed.state.reasoning->default_effort);
}

TEST(DesktopAccount, LifetimeRespectsServerAndCapsAtFifteenDays) {
    constexpr int days15 = 15 * 24 * 3600;
    for (const int ttl : {900, days15, days15 * 2}) {
        auto service = std::make_shared<FakeAccountService>();
        service->sign_in(8);
        service->lifetime_seconds = ttl;
        auto account = process(service);
        ASSERT_EQ(account->command("sync")["account"]["id"], 8);
        const auto catalog = account->catalog();
        const auto first = service->access;
        service->now += std::chrono::seconds((std::min)(ttl, days15) - 31);
        EXPECT_EQ(catalog->access_token({}).value, first);
        service->now += std::chrono::seconds(1);
        EXPECT_NE(catalog->access_token({}).value, first);
        EXPECT_EQ(service->renewals, 2);
    }
}

TEST(DesktopAccount, MissingLockStopsLoginRefreshAndLogout) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    auto account = process(service);
    account->command("sync");
    const auto old = service->vault;
    const auto catalog = account->catalog();
    ASSERT_TRUE(catalog);
    service->lock_available = false;
    EXPECT_TRUE(catalog->access_token(service->access).offline);
    EXPECT_EQ(account->command("logout")["account"]["id"], 8);
    const auto url = account->command("login").at("url").get<std::string>();
    EXPECT_FALSE(account->callback(url.substr(url.find("&state=") + 7, 43), "code"));
    EXPECT_EQ(service->renewals, 1);
    EXPECT_EQ(service->revokes, 0);
    EXPECT_EQ(service->vault, old);
    service->lock_available = true;
    EXPECT_FALSE(catalog->access_token({}).value.empty());
}

TEST(DesktopAccount, VaultReadFailureCannotReplayOrEraseAnotherRenewal) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    auto account = process(service);
    account->command("sync");
    const auto catalog = account->catalog();
    const auto old = service->access;
    process(service)->command("sync");
    const auto other = service->vault;
    service->readable = false;
    EXPECT_TRUE(catalog->access_token(old).offline);
    EXPECT_EQ(account->command("logout")["account"]["id"], 8);
    EXPECT_EQ(service->vault, other);
    EXPECT_EQ(service->replays, 0);
    EXPECT_TRUE(service->device);
    service->readable = true;
    EXPECT_FALSE(catalog->access_token({}).value.empty());
    service->vault.clear();
    EXPECT_TRUE(catalog->access_token(service->access).value.empty());
    EXPECT_EQ(service->renewals, 3);
}

TEST(DesktopAccount, StaleLogoutPreservesDifferentAccount) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    auto first = process(service);
    ASSERT_EQ(first->command("sync")["account"]["id"], 8);
    service->sign_in(9);
    EXPECT_TRUE(first->command("logout")["account"].is_null());
    EXPECT_EQ(service->revokes, 0);
    EXPECT_TRUE(service->device);
    EXPECT_FALSE(service->vault.empty());
    EXPECT_EQ(process(service)->command("sync")["account"]["id"], 9);
}

TEST(DesktopAccount, AdoptedProfileRefusalStopsUntilNextSync) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    auto account = process(service);
    account->command("sync");
    const auto catalog = account->catalog();
    const auto old = service->access;
    process(service)->command("sync");
    service->profile_refused = true;
    const int before = service->renewals;
    const auto denied = catalog->access_token(old);
    EXPECT_TRUE(denied.denied);
    EXPECT_FALSE(denied.offline);
    EXPECT_TRUE(denied.value.empty());
    EXPECT_TRUE(catalog->access_token({}).denied);
    EXPECT_LE(service->renewals - before, 2);
    service->profile_refused = false;
    EXPECT_EQ(account->command("sync")["account"]["id"], 8);
    EXPECT_EQ(catalog->access_token({}).value, service->access);
}

// 触发场景:访问令牌在本地还没到期,服务端却已经不认(同一份登录被别的进程续期,
//           或电脑睡眠期间本地计时没有前进)。分别从页面同步和模型请求两条路撞上。
// 期望行为:先续期再重试;登录状态、凭据库里的令牌都还在,服务端没有看到重放。
// 回归:资料接口回 401 就整个登出并删掉凭据库里的令牌,用户得重新登录。
TEST(DesktopAccount, RefusedAccessTokenIsRenewedInsteadOfSigningOut) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    auto account = process(service);
    ASSERT_EQ(account->command("sync")["account"]["id"], 8);
    const auto catalog = account->catalog();
    const auto first = catalog->access_token({}).value;
    ASSERT_EQ(first, service->access);

    service->access = "acd_" + generate_auth_token();  // 服务端作废了手里的这个
    const auto state = account->command("sync");
    EXPECT_EQ(state["account"]["id"], 8);
    EXPECT_TRUE(state["error"].get<std::string>().empty());
    EXPECT_EQ(catalog->access_token({}).value, service->access);
    EXPECT_NE(service->access, first);

    // 模型请求拿到 401 后带着被拒的令牌来换:换到新的;同一个被拒令牌再来一次
    // (并发的另一个请求)不重复续期,直接拿到已经换好的那个。
    const auto held = service->access;
    const int renewals = service->renewals;
    service->access = "acd_" + generate_auth_token();
    const auto renewed = catalog->access_token(held);
    EXPECT_EQ(renewed.value, service->access);
    EXPECT_EQ(service->renewals, renewals + 1);
    EXPECT_EQ(catalog->access_token(held).value, renewed.value);
    EXPECT_EQ(service->renewals, renewals + 1);
    EXPECT_EQ(service->replays, 0);
    EXPECT_EQ(service->vault, service->refresh);
}

// 触发场景:两个 ACECode 进程共用同一份登录(多开,或开发版与安装版同时运行),轮流
//           续期;随后其中一个退出登录。
// 期望行为:后续期的进程先取凭据库里最新的令牌再换,服务端始终没有看到重放,两边
//           都保持登录;退出登录吊销的是当前有效的那个令牌。
// 回归:每个进程只用自己启动时读到的令牌。第二个进程一续期就是重放,服务端吊销整
//       台设备,两个进程都被登出,凭据库也被清空。
TEST(DesktopAccount, ProcessesSharingALoginRenewFromTheStoredToken) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    auto first = process(service);
    auto second = process(service);
    ASSERT_EQ(first->command("sync")["account"]["id"], 8);
    ASSERT_EQ(second->command("sync")["account"]["id"], 8);
    const auto first_catalog = first->catalog();
    const auto second_catalog = second->catalog();
    for (int round = 0; round < 3; ++round) {
        // 另一个进程续期后,这边手里的访问令牌就作废了:请求拿到 401 再来换。
        const auto a = first_catalog->access_token({}).value;
        EXPECT_EQ(first_catalog->access_token(a == service->access ? "" : a).value, service->access);
        const auto b = second_catalog->access_token({}).value;
        EXPECT_EQ(second_catalog->access_token(b == service->access ? "" : b).value, service->access);
    }
    EXPECT_EQ(service->replays, 0);
    EXPECT_TRUE(service->device);
    EXPECT_EQ(first->command("status")["account"]["id"], 8);
    EXPECT_EQ(second->command("status")["account"]["id"], 8);
    EXPECT_EQ(service->vault, service->refresh);

    EXPECT_TRUE(first->command("logout")["account"].is_null());
    EXPECT_TRUE(service->vault.empty());
    EXPECT_EQ(service->replays, 0);
}

// 触发场景:续期的那一刻账号服务连不上(断网、代理抖动),之后恢复。
// 期望行为:取令牌的结果标成「服务不可达」而不是「未登录」,登录状态和凭据库里的
//           令牌原样保留;恢复后同一个会话继续拿到令牌。
// 回归:两种情况都返回空令牌,provider 一律报不可重试的 login required。
TEST(DesktopAccount, RenewalOutageKeepsTheLoginAndIsReportedAsOffline) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    auto account = process(service);
    ASSERT_EQ(account->command("sync")["account"]["id"], 8);
    const auto catalog = account->catalog();
    const auto held = catalog->access_token({}).value;
    const auto stored = service->vault;

    service->online = false;
    const auto offline = catalog->access_token(held);  // 被拒 + 续期连不上
    EXPECT_TRUE(offline.value.empty());
    EXPECT_TRUE(offline.offline);
    EXPECT_EQ(service->vault, stored);
    EXPECT_EQ(account->command("status")["account"]["id"], 8);

    service->online = true;
    const auto recovered = catalog->access_token(held);
    EXPECT_FALSE(recovered.offline);
    EXPECT_EQ(recovered.value, service->access);

    // 对照:续期本身被拒(设备已在别处注销)才是登出,此时不算「不可达」。
    service->device = false;
    const auto ended = catalog->access_token(recovered.value);
    EXPECT_TRUE(ended.value.empty());
    EXPECT_FALSE(ended.offline);
    EXPECT_TRUE(service->vault.empty());
    EXPECT_EQ(account->command("status")["error"], "expired");
}

// 触发场景:续期一直成功,资料接口却对刚续出来的新令牌也回 401。服务端的资料
//           查询比续期多几个条件(钱包密钥要启用、账号功能开关要打开),所以这
//           不是登录失效;两个实例同时同步、互相作废令牌时也会连着碰到两次。
// 期望行为:本次同步算失败,账号仍显示已登录,凭据库里的令牌还在,不报 expired;
//           服务端恢复后下一次同步照常成功。
// 回归:续期重试后的第二个 401 仍然登出并清空凭据库。服务端关一次开关,所有
//       客户端下一次同步都会被登出。
TEST(DesktopAccount, ProfileRefusalNeverEndsTheLogin) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    auto account = process(service);
    ASSERT_EQ(account->command("sync")["account"]["id"], 8);

    service->profile_refused = true;
    const auto refused = account->command("sync");
    EXPECT_EQ(refused["account"]["id"], 8);
    EXPECT_NE(refused["error"], "expired");
    EXPECT_FALSE(service->vault.empty());
    EXPECT_EQ(service->vault, service->refresh);
    EXPECT_EQ(service->replays, 0);
    EXPECT_TRUE(service->device);

    service->profile_refused = false;
    const auto recovered = account->command("sync");
    EXPECT_EQ(recovered["account"]["id"], 8);
    EXPECT_TRUE(recovered["error"].get<std::string>().empty());
    EXPECT_EQ(account->catalog()->access_token({}).value, service->access);
}

// 触发场景:桌面版启动时自动恢复上次的会话,它用的是账号模型;这时页面的第一次
//           账号同步还没完成,配置里没有账号模型目录。随后同步完成,目录发布。
// 期望行为:恢复出来的会话先是「模型不可用」;目录发布后对它做一次模型重载(账号
//           路由在发布目录后对用账号模型的空闲会话做的就是这一步),模型恢复可用。
// 回归防护:目录发布本身不会让它恢复 —— 不重载的话,这个会话会一直显示模型不可用,
//           直到用户发下一条消息。
TEST(DesktopAccount, SessionResumedBeforeTheFirstSyncRecoversOnceTheCatalogIsPublished) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    auto account = process(service);
    ASSERT_EQ(account->command("sync")["account"]["id"], 8);
    const std::string model_name = "(acecode:8) aurora";

    const auto cwd = std::filesystem::temp_directory_path() /
        ("acecode_desktop_account_" + generate_auth_token().substr(0, 12));
    std::filesystem::create_directories(cwd);
    const auto project_dir = SessionStorage::get_project_dir(cwd.string());
    std::filesystem::remove_all(project_dir);
    const std::string id = "20261215-010203-acc8";
    {
        SessionManager writer;
        writer.start_session(cwd.string(), "openai", "aurora", id, model_name, "daemon");
        ChatMessage message;
        message.role = "user";
        message.content = "hello";
        writer.on_message(message);
        writer.finalize();
    }

    AppConfig cfg;  // 页面还没同步:没有账号目录,也没有保存的模型
    ToolExecutor tools;
    PermissionManager permissions;
    std::shared_mutex config_mu;
    SessionRegistryDeps deps;
    deps.tools = &tools;
    deps.cwd = cwd.string();
    deps.config = &cfg;
    deps.config_mutex = &config_mu;
    deps.template_permissions = &permissions;
    SessionRegistry registry(std::move(deps));
    ASSERT_TRUE(registry.resume(id));
    auto state = registry.current_model_state(id);
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->name, model_name);
    EXPECT_TRUE(state->deleted);

    {
        std::unique_lock<std::shared_mutex> lock(config_mu);
        publish_desktop_catalog(cfg, account->catalog());
    }
    // 目录到了,但没人重载:会话仍停在不可用。
    state = registry.current_model_state(id);
    ASSERT_TRUE(state.has_value());
    EXPECT_TRUE(state->deleted);
    const auto reloaded = registry.reload_model_profile(id, false);
    ASSERT_TRUE(reloaded.has_value());
    EXPECT_TRUE(reloaded->ok) << reloaded->error;
    state = registry.current_model_state(id);
    ASSERT_TRUE(state.has_value());
    EXPECT_FALSE(state->deleted);
    EXPECT_EQ(state->model, "aurora");
    auto entry = registry.acquire(id);
    ASSERT_TRUE(entry && entry->model_binding);
    EXPECT_TRUE(entry->model_binding->provider_snapshot());

    registry.destroy(id);
    std::filesystem::remove_all(project_dir);
    std::filesystem::remove_all(cwd);
}

// 触发场景:另一个进程换了账号登录,凭据库里现在是另一个账号的令牌;本进程里还有
//           用旧账号模型的会话在发请求。
// 期望行为:本进程接手凭据库里的登录后先确认它是谁的。不是原账号就不给旧会话令牌
//           (按未登录处理,不标成服务不可达),并把目录换成新账号的。
// 回归防护:没有这一步,旧账号的会话会花掉新账号钱包里的钱。
TEST(DesktopAccount, AdoptedLoginOfAnotherAccountIsNotHandedToOldSessions) {
    auto service = std::make_shared<FakeAccountService>();
    service->sign_in(8);
    auto account = process(service);
    ASSERT_EQ(account->command("sync")["account"]["id"], 8);
    const auto old_catalog = account->catalog();
    const auto held = old_catalog->access_token({}).value;
    ASSERT_FALSE(held.empty());

    service->sign_in(9);  // 别的进程里换成了账号 9
    const auto refused = old_catalog->access_token(held);
    EXPECT_TRUE(refused.value.empty());
    EXPECT_FALSE(refused.offline);
    EXPECT_EQ(service->replays, 0);

    const auto state = account->command("status");
    EXPECT_EQ(state["account"]["id"], 9);
    const auto new_catalog = account->catalog();
    ASSERT_TRUE(new_catalog);
    ASSERT_EQ(new_catalog->profiles.size(), 1u);
    EXPECT_EQ(new_catalog->profiles[0].name, "(acecode:9) aurora");
    EXPECT_EQ(new_catalog->access_token({}).value, service->access);
    EXPECT_TRUE(old_catalog->access_token({}).value.empty());
}

// 上次成功取到的模型列表存盘(DesktopAccount::use_catalog_cache)。每条用例用自己的临时文件,
// 不碰真实数据目录;没有调用 use_catalog_cache 的用例完全不读写磁盘。
class DesktopAccountCatalogCache : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = std::filesystem::temp_directory_path() /
            ("acecode_desktop_models_" + generate_auth_token().substr(0, 12));
        std::filesystem::create_directories(dir_);
        service_->sign_in(8);
        service_->models = Json::array({{{"id", "aurora"}, {"input_multiplier", 1.0}},
                                        {{"id", "gpt-6-luna"}}});
    }
    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
    // 一次新的后台启动:内存状态全空,凭据库和存盘文件沿用。
    std::shared_ptr<DesktopAccount> start() {
        auto account = process(service_);
        account->use_catalog_cache((dir_ / "desktop-models.json").string());
        return account;
    }
    std::string file() const {
        std::ifstream in(dir_ / "desktop-models.json", std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }
    static std::vector<std::string> names(const std::shared_ptr<DesktopAccount>& account) {
        std::vector<std::string> out;
        if (const auto catalog = account->catalog())
            for (const auto& profile : catalog->profiles) out.push_back(profile.name);
        return out;
    }
    const std::vector<std::string> both_{"(acecode:8) aurora", "(acecode:8) gpt-6-luna"};
    std::filesystem::path dir_;
    std::shared_ptr<FakeAccountService> service_ = std::make_shared<FakeAccountService>();
};

// 触发场景:上次运行取到过模型;这次启动时账号服务连不上,之后恢复。
// 期望行为:同步报 offline,但账号和两个模型都在(倍率也在);此时要令牌得到「服务不可达」
//           而不是「未登录」;服务恢复后同一份目录直接能拿到令牌,不用等下一次同步。
// 回归:目录只在内存里,启动时同步失败一次就看不到任何账号模型,要等 5 分钟后的下一次同步。
TEST_F(DesktopAccountCatalogCache, OfflineStartShowsTheLastModels) {
    ASSERT_EQ(start()->command("sync")["account"]["id"], 8);
    service_->online = false;
    auto account = start();
    const auto state = account->command("sync");
    EXPECT_EQ(state["error"], "offline");
    EXPECT_EQ(state["account"]["id"], 8);
    EXPECT_TRUE(state["account"]["wallet_balance"].is_null());
    EXPECT_EQ(names(account), both_);
    const auto catalog = account->catalog();
    ASSERT_TRUE(catalog);
    EXPECT_EQ(catalog->input_multipliers.at("aurora"), 1.0);
    EXPECT_TRUE(catalog->access_token({}).offline);

    service_->online = true;
    EXPECT_EQ(catalog->access_token({}).value, service_->access);
    EXPECT_EQ(service_->replays, 0);
}

// 触发场景:页面的第一次同步还没发出网络请求,后台先读存盘(账号路由就是这么做的);
//           随后同步成功,服务端的列表没有变化。
// 期望行为:读存盘不发请求就有模型;同步后目录还是同一个对象,不会让会话再重载一遍。
TEST_F(DesktopAccountCatalogCache, RestoreNeedsNoRequestAndAnUnchangedListKeepsTheSnapshot) {
    start()->command("sync");
    const int renewals = service_->renewals, profiles = service_->profiles;
    auto account = start();
    account->restore();
    EXPECT_EQ(names(account), both_);
    EXPECT_EQ(service_->renewals, renewals);
    EXPECT_EQ(service_->profiles, profiles);
    const auto restored = account->catalog();
    EXPECT_EQ(account->command("sync")["account"]["wallet_balance"], 100);
    EXPECT_EQ(account->catalog(), restored);
}

// 触发场景:服务端的上游账号额度用完,资料接口仍回 200,但 models 是空数组。分别发生在
//           运行中、重启后第一次同步、重新登录前没有内存状态时;之后服务端给出新的列表。
// 期望行为:空列表不覆盖上次的模型(内存和文件都不覆盖);非空的新列表照常整份替换。
// 回归:运行中一次空应答就把所有账号模型清掉,过一会儿又自己回来。
TEST_F(DesktopAccountCatalogCache, AnEmptyReplyKeepsTheLastModels) {
    auto account = start();
    account->command("sync");
    const auto stored = file();
    service_->models = Json::array();
    EXPECT_EQ(account->command("sync")["error"], "");
    EXPECT_EQ(names(account), both_);
    auto restarted = start();
    EXPECT_EQ(restarted->command("sync")["error"], "");
    EXPECT_EQ(names(restarted), both_);
    EXPECT_EQ(file(), stored);

    service_->models = Json::array({{{"id", "gpt-6-luna"}}});
    account->command("sync");
    EXPECT_EQ(names(account), std::vector<std::string>{"(acecode:8) gpt-6-luna"});
    service_->online = false;
    auto offline = start();
    offline->command("sync");
    EXPECT_EQ(names(offline), std::vector<std::string>{"(acecode:8) gpt-6-luna"});
}

// 触发场景:存盘的是账号 8 的列表,凭据库里已经换成账号 9 的登录;启动时先离线后恢复,
//           且账号 9 这时拿到的是空列表。
// 期望行为:账号 8 的旧目录拿不到账号 9 的令牌;账号 9 也不会沿用账号 8 的模型。
// 回归防护:否则会话会花掉另一个账号钱包里的钱。
TEST_F(DesktopAccountCatalogCache, AnotherAccountNeverUsesTheStoredList) {
    start()->command("sync");
    service_->sign_in(9);
    service_->models = Json::array();
    service_->online = false;
    auto account = start();
    account->command("sync");
    const auto old = account->catalog();
    ASSERT_TRUE(old);
    service_->online = true;
    const auto refused = old->access_token({});
    EXPECT_TRUE(refused.value.empty());
    EXPECT_FALSE(refused.offline);
    EXPECT_EQ(account->command("sync")["account"]["id"], 9);
    EXPECT_TRUE(names(account).empty());
}

// 触发场景:离线启动后网络恢复,用户没等下一次同步就点退出登录;之后再启动。
// 期望行为:能退出(此时手里还没有访问令牌,要先续期确认身份),文件里不再有账号信息,
//           下次启动没有账号模型。凭据库是空的时候,即使文件还在也不恢复。
TEST_F(DesktopAccountCatalogCache, LogoutForgetsTheStoredList) {
    start()->command("sync");
    const auto stored = file();
    EXPECT_NE(stored.find("aurora"), std::string::npos);
    EXPECT_EQ(stored.find(service_->access), std::string::npos);
    EXPECT_EQ(stored.find(service_->refresh), std::string::npos);
    EXPECT_EQ(stored.find("wallet_balance"), std::string::npos);

    service_->online = false;
    auto account = start();
    account->command("sync");
    service_->online = true;
    const auto state = account->command("logout");
    EXPECT_TRUE(state["account"].is_null());
    EXPECT_EQ(state["error"], "");
    EXPECT_TRUE(service_->vault.empty());
    EXPECT_EQ(file().find("aurora"), std::string::npos);

    std::ofstream(dir_ / "desktop-models.json", std::ios::binary) << stored;
    auto signed_out = start();
    signed_out->command("sync");
    EXPECT_FALSE(signed_out->catalog());
}

// 触发场景:存盘文件被截断,或结构对不上(images 的值不是文字)。
// 期望行为:当作没有存盘,不抛异常;能连上时照常取到列表并把文件写好。
TEST_F(DesktopAccountCatalogCache, DamagedFileIsIgnoredAndRewritten) {
    for (const std::string damaged : {R"({"account":{"id":8)",
             R"({"account":{"id":8,"username":"demo"},"profile":{"models":[{"id":"aurora"}],"images":{"a":1}}})"}) {
        std::ofstream(dir_ / "desktop-models.json", std::ios::binary) << damaged;
        auto account = start();
        account->restore();
        EXPECT_FALSE(account->catalog()) << damaged;
        EXPECT_EQ(account->command("sync")["account"]["id"], 8);
        EXPECT_EQ(names(account), both_);
        EXPECT_NE(file().find("gpt-6-luna"), std::string::npos);
    }
}
} // namespace
} // namespace acecode::web

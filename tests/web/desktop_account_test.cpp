#include "web/handlers/desktop_account.hpp"
#include "web/handlers/image_generation_handler.hpp"
#include "web/handlers/models_handler.hpp"
#include "config/saved_models_revision.hpp"
#include "tool/image_generate/image_generation_policy.hpp"
#include "provider/provider_factory.hpp"
#include "session_host/session_model_resolution.hpp"
#include "session_host/session_registry.hpp"
#include "utils/token.hpp"
#include <gtest/gtest.h>

namespace acecode::web {
namespace {
using Json = nlohmann::json;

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
            [f](const std::string& s) { f->vault = s; return true; });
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
    EXPECT_EQ(endpoint.account->access_token(), f->access);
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
    EXPECT_TRUE(endpoint.account->access_token().empty());
    EXPECT_EQ(account->command("sync")["account"]["id"], 8);
    EXPECT_NE(previous, f->refresh);
    f->online = false;
    EXPECT_EQ(account->command("sync")["account"]["id"], 8);
    f->online = true;
    auto old = account->catalog();
    EXPECT_TRUE(account->command("logout")["account"].is_null());
    EXPECT_TRUE(old->access_token().empty());
    EXPECT_TRUE(f->vault.empty());
    EXPECT_EQ(f->revokes, 1);
    publish_desktop_catalog(cfg, account->catalog());
    EXPECT_FALSE(session_model_detail::resolve_target_for_name(deps, target.state.name).profile);
}
} // namespace
} // namespace acecode::web

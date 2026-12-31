// 场景:详情面板拉出成面板窗口后,面板页面经原生转接调用主窗口的内嵌浏览器 binding。
// 这里覆盖消息格式、白名单、回复拼装,以及转接期间的「调用方窗口」。
#include <gtest/gtest.h>
#include "desktop/panel_window_bindings.hpp"

#include <nlohmann/json.hpp>

#include <stdexcept>
#include <string>
#include <vector>

namespace {

using acecode::desktop::PanelBindingRegistry;
using acecode::desktop::panel_agent_browser_init_script;
using acecode::desktop::panel_bridge_reply;
using acecode::desktop::panel_window_bridge_allows;
using acecode::desktop::parse_panel_bridge_call;

std::string call_message(const nlohmann::json& overrides = nlohmann::json::object()) {
    nlohmann::json message{
        {"type", "acecode:panel-agent-browser:call:v1"},
        {"id", "call-1"},
        {"name", "aceDesktop_agentBrowserSetLayout"},
        {"args", nlohmann::json::array({{{"page_id", "browser-1"}, {"visible", true}}})},
    };
    for (const auto& [key, value] : overrides.items()) {
        if (value.is_null()) {
            message.erase(key);
        } else {
            message[key] = value;
        }
    }
    return message.dump();
}

TEST(PanelWindowBindings, OnlyAgentBrowserBindingsAreExposed) {
    EXPECT_TRUE(panel_window_bridge_allows("aceDesktop_agentBrowserSetLayout"));
    EXPECT_TRUE(panel_window_bridge_allows("aceDesktop_agentBrowserAnnotationCommand"));
    EXPECT_FALSE(panel_window_bridge_allows("aceDesktop_agentBrowser"));
    EXPECT_FALSE(panel_window_bridge_allows("aceDesktop_openDevTools"));
    EXPECT_FALSE(panel_window_bridge_allows("aceDesktop_setLastSession"));
    EXPECT_FALSE(panel_window_bridge_allows("aceDesktop_agentBrowserX.y"));
    EXPECT_FALSE(panel_window_bridge_allows("aceDesktop_agentBrowser Hide"));
    EXPECT_FALSE(panel_window_bridge_allows(std::string("aceDesktop_agentBrowser") +
                                            std::string(100, 'a')));
}

TEST(PanelWindowBindings, ParsesAWellFormedCall) {
    const auto call = parse_panel_bridge_call(call_message());
    ASSERT_TRUE(call.has_value());
    EXPECT_EQ(call->id, "call-1");
    EXPECT_EQ(call->name, "aceDesktop_agentBrowserSetLayout");
    const auto args = nlohmann::json::parse(call->args_json);
    ASSERT_TRUE(args.is_array());
    EXPECT_EQ(args[0]["page_id"], "browser-1");
}

TEST(PanelWindowBindings, RejectsMalformedOrForeignCalls) {
    // 关闭 / 提到前台那两条字符串照旧由 parse_panel_window_message 处理。
    EXPECT_FALSE(parse_panel_bridge_call("acecode:panel-window:close:v1"));
    EXPECT_FALSE(parse_panel_bridge_call("{not json"));
    EXPECT_FALSE(parse_panel_bridge_call("[]"));
    EXPECT_FALSE(parse_panel_bridge_call(call_message({{"type", "acecode:other:v1"}})));
    EXPECT_FALSE(parse_panel_bridge_call(call_message({{"name", "aceDesktop_openDevTools"}})));
    EXPECT_FALSE(parse_panel_bridge_call(call_message({{"name", nullptr}})));
    EXPECT_FALSE(parse_panel_bridge_call(call_message({{"args", "x"}})));
    EXPECT_FALSE(parse_panel_bridge_call(call_message({{"args", nullptr}})));
    EXPECT_FALSE(parse_panel_bridge_call(call_message({{"id", ""}})));
    EXPECT_FALSE(parse_panel_bridge_call(call_message({{"id", 7}})));
    EXPECT_FALSE(parse_panel_bridge_call(call_message({{"id", "a\"b"}})));
    EXPECT_FALSE(parse_panel_bridge_call(call_message({{"id", std::string(65, 'a')}})));
}

TEST(PanelWindowBindings, ReplyCarriesTheBindingResult) {
    const auto reply = nlohmann::json::parse(panel_bridge_reply("call-1", R"({"ok":true,"n":2})"));
    EXPECT_EQ(reply["type"], "acecode:panel-agent-browser:reply:v1");
    EXPECT_EQ(reply["id"], "call-1");
    EXPECT_EQ(reply["result"]["ok"], true);
    EXPECT_EQ(reply["result"]["n"], 2);

    const auto broken = nlohmann::json::parse(panel_bridge_reply("call-2", "{oops"));
    EXPECT_EQ(broken["result"]["ok"], false);
    const auto null_result = nlohmann::json::parse(panel_bridge_reply("call-3", "null"));
    EXPECT_TRUE(null_result["result"].is_null());
}

TEST(PanelWindowBindings, InitScriptOnlyForDesktopPlatforms) {
    EXPECT_EQ(panel_agent_browser_init_script("macos"),
              "window.__ACECODE_PANEL_AGENT_BROWSER__ = true;\nwindow.__ACECODE_OS__ = \"macos\";");
    EXPECT_NE(panel_agent_browser_init_script("windows").find("\"windows\""), std::string::npos);
    EXPECT_NE(panel_agent_browser_init_script("linux").find("\"linux\""), std::string::npos);
    EXPECT_TRUE(panel_agent_browser_init_script("bsd").empty());
    EXPECT_TRUE(panel_agent_browser_init_script("macos\";alert(1);//").empty());
}

TEST(PanelWindowBindings, RegistryKeepsOnlyAllowedBindings) {
    PanelBindingRegistry registry;
    const auto noop = [](const std::string&, const PanelBindingRegistry::Reply& reply) {
        reply("null");
    };
    EXPECT_TRUE(registry.add("aceDesktop_agentBrowserHide", noop));
    EXPECT_FALSE(registry.add("aceDesktop_openDevTools", noop));
    EXPECT_FALSE(registry.add("aceDesktop_agentBrowserGetState", nullptr));
    EXPECT_TRUE(registry.contains("aceDesktop_agentBrowserHide"));
    EXPECT_FALSE(registry.contains("aceDesktop_openDevTools"));
}

TEST(PanelWindowBindings, CallerIsThePanelWindowOnlyDuringTheCall) {
    PanelBindingRegistry registry;
    int panel_window = 0;
    void* seen = reinterpret_cast<void*>(0x1);
    registry.add("aceDesktop_agentBrowserSetLayout",
                 [&registry, &seen](const std::string& args, const PanelBindingRegistry::Reply& reply) {
                     seen = registry.caller();
                     reply(args);
                 });
    std::vector<std::string> replies;
    registry.call(&panel_window, "aceDesktop_agentBrowserSetLayout", "[1]",
                  [&replies](const std::string& result) { replies.push_back(result); });
    EXPECT_EQ(seen, &panel_window);
    EXPECT_EQ(registry.caller(), nullptr);
    ASSERT_EQ(replies.size(), 1u);
    EXPECT_EQ(replies[0], "[1]");
}

TEST(PanelWindowBindings, MissingOrThrowingBindingRepliesOnceWithFailure) {
    PanelBindingRegistry registry;
    int panel_window = 0;
    std::vector<std::string> replies;
    const auto collect = [&replies](const std::string& result) { replies.push_back(result); };

    registry.call(&panel_window, "aceDesktop_agentBrowserMissing", "[]", collect);
    ASSERT_EQ(replies.size(), 1u);
    EXPECT_EQ(nlohmann::json::parse(replies[0])["ok"], false);

    registry.add("aceDesktop_agentBrowserThrows",
                 [](const std::string&, const PanelBindingRegistry::Reply& reply) {
                     reply(R"({"ok":true})");
                     throw std::runtime_error("boom");
                 });
    registry.call(&panel_window, "aceDesktop_agentBrowserThrows", "[]", collect);
    ASSERT_EQ(replies.size(), 2u);
    EXPECT_EQ(nlohmann::json::parse(replies[1])["ok"], true);
    EXPECT_EQ(registry.caller(), nullptr);

    // 异步 binding:回复晚到,只送达一次。
    PanelBindingRegistry::Reply later;
    registry.add("aceDesktop_agentBrowserLater",
                 [&later](const std::string&, PanelBindingRegistry::Reply reply) {
                     later = std::move(reply);
                 });
    registry.call(&panel_window, "aceDesktop_agentBrowserLater", "[]", collect);
    EXPECT_EQ(replies.size(), 2u);
    ASSERT_TRUE(later);
    later(R"({"ok":true,"late":true})");
    later(R"({"ok":true,"late":"again"})");
    ASSERT_EQ(replies.size(), 3u);
    EXPECT_EQ(nlohmann::json::parse(replies[2])["late"], true);
}

} // namespace

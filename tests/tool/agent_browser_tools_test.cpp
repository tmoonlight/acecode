#include "tool/agent_browser/browser_tools.hpp"
#include "tool/agent_browser/cdp_client.hpp"

#include <gtest/gtest.h>

#include "test_support/desktop/scoped_agent_browser_desktop.hpp"

#include <algorithm>
#include <iterator>

using namespace acecode;
using namespace acecode::agent_browser;

TEST(AgentBrowserTools, ParsesBoundedSemanticElementReferences) {
    ASSERT_TRUE(parse_agent_browser_element_ref("@e17").has_value());
    EXPECT_EQ(parse_agent_browser_element_ref("@e17")->index, 17);
    EXPECT_FALSE(parse_agent_browser_element_ref("e17"));
    EXPECT_FALSE(parse_agent_browser_element_ref("@e0"));
    EXPECT_FALSE(parse_agent_browser_element_ref("@e1x"));
    EXPECT_FALSE(parse_agent_browser_element_ref("@e10001"));
}

TEST(AgentBrowserTools, SnapshotContractUsesRevisionedRefsWithoutHostBindings) {
    const std::string script = agent_browser_snapshot_script();
    EXPECT_NE(script.find("__aceAgentBrowserSnapshot"), std::string::npos);
    EXPECT_NE(script.find("revision"), std::string::npos);
    EXPECT_NE(script.find("options.revision"), std::string::npos);
    EXPECT_NE(script.find("@e${index + 1}"), std::string::npos);
    EXPECT_EQ(script.find("__aceAgentBrowserSnapshotOptions"), std::string::npos);
    EXPECT_EQ(script.find("chrome.webview"), std::string::npos);
    EXPECT_EQ(script.find("aceDesktop"), std::string::npos);
}

TEST(AgentBrowserTools, VisiblePointerScriptIsIsolatedAndNonInteractive) {
    const std::string script = agent_browser_pointer_script(
        12.5, 34.25, "click");

    EXPECT_NE(
        script.find("__acecode_agent_browser_ai_pointer_v1"),
        std::string::npos);
    EXPECT_NE(script.find("\"action\":\"click\""), std::string::npos);
    EXPECT_NE(script.find("\"x\":12.5"), std::string::npos);
    EXPECT_NE(script.find("\"y\":34.25"), std::string::npos);
    EXPECT_NE(script.find("attachShadow({mode:'open'})"), std::string::npos);
    EXPECT_NE(script.find(":host{all:initial}"), std::string::npos);
    EXPECT_EQ(
        script.find(":host{all:initial!important}"),
        std::string::npos);
    EXPECT_NE(script.find("pointer-events':'none'"), std::string::npos);
    EXPECT_NE(
        script.find("const critical={display:'block',position:'fixed'"),
        std::string::npos);
    EXPECT_EQ(script.find("const critical={all:"), std::string::npos);
    EXPECT_NE(script.find("host.removeAttribute('style')"), std::string::npos);
    EXPECT_NE(script.find("aria-hidden"), std::string::npos);
    EXPECT_NE(script.find("badge.textContent='AI'"), std::string::npos);
    EXPECT_NE(script.find("prefers-reduced-motion:reduce"), std::string::npos);
    EXPECT_NE(script.find("setTimeout"), std::string::npos);
    EXPECT_EQ(script.find("chrome.webview"), std::string::npos);
    EXPECT_EQ(script.find("aceDesktop"), std::string::npos);

    const std::string drag = agent_browser_pointer_script(1, 2, "drag");
    EXPECT_NE(drag.find("\"action\":\"drag\""), std::string::npos);

    const std::string fallback = agent_browser_pointer_script(1, 2, "unknown");
    EXPECT_NE(fallback.find("\"action\":\"hover\""), std::string::npos);
    EXPECT_EQ(fallback.find("\"action\":\"unknown\""), std::string::npos);
}

TEST(AgentBrowserTools, EvaluatePointerObserverCapturesOnlySyntheticMouseEvents) {
    const std::string install =
        agent_browser_evaluate_pointer_observer_script(true);

    EXPECT_NE(
        install.find("__acecodeEvaluatePointerObserverV1"),
        std::string::npos);
    EXPECT_NE(install.find("event.isTrusted!==false"), std::string::npos);
    EXPECT_NE(install.find("'pointerdown','mousedown','click'"), std::string::npos);
    EXPECT_NE(install.find("'mousemove','wheel'"), std::string::npos);
    EXPECT_NE(install.find("event.clientX"), std::string::npos);
    EXPECT_NE(install.find("event.clientY"), std::string::npos);
    EXPECT_NE(install.find("getBoundingClientRect"), std::string::npos);
    EXPECT_NE(install.find("zeroOutsideTarget"), std::string::npos);
    EXPECT_NE(install.find("globalThis.addEventListener"), std::string::npos);
    EXPECT_NE(
        install.find("__acecode_agent_browser_ai_pointer_v1"),
        std::string::npos);
    EXPECT_NE(install.find("setTimeout(remove,20000)"), std::string::npos);
    EXPECT_EQ(install.find("chrome.webview"), std::string::npos);
    EXPECT_EQ(install.find("aceDesktop"), std::string::npos);

    const std::string remove =
        agent_browser_evaluate_pointer_observer_script(false);
    EXPECT_NE(remove.find("state.remove()"), std::string::npos);
    EXPECT_EQ(remove.find("globalThis.addEventListener"), std::string::npos);
}

TEST(AgentBrowserTools, RejectsAmbiguousInteractionTargetsBeforeConnecting) {
    const acecode::test_support::ScopedAgentBrowserDesktop desktop;
    ToolExecutor tools;
    register_agent_browser_tools(tools);

    const ToolResult click = tools.execute("browser_click", "{}");
    EXPECT_FALSE(click.success);
    const auto click_output = nlohmann::json::parse(click.output);
    EXPECT_EQ(click_output["error"]["code"], "invalid_arguments");

    const ToolResult wait = tools.execute(
        "browser_wait", R"({"condition":"element_hidden","timeout_ms":100})");
    EXPECT_FALSE(wait.success);
    const auto wait_output = nlohmann::json::parse(wait.output);
    EXPECT_EQ(wait_output["error"]["code"], "invalid_arguments");
}

TEST(AgentBrowserTools, RegistersStructuredDesktopToolSet) {
    const acecode::test_support::ScopedAgentBrowserDesktop desktop;
    ToolExecutor tools;
    register_agent_browser_tools(tools);
    for (const auto& name : agent_browser_tool_names()) {
        EXPECT_TRUE(tools.has_tool(name)) << name;
    }
    const auto definitions = tools.get_tool_definitions();
    for (const auto& name : agent_browser_tool_names()) {
        const auto definition = std::find_if(
            definitions.begin(), definitions.end(),
            [&name](const ToolDef& candidate) {
                return candidate.name == name;
            });
        ASSERT_NE(definition, definitions.end()) << name;
        ASSERT_TRUE(definition->parameters.contains("properties")) << name;
        EXPECT_TRUE(definition->parameters["properties"].contains("page_id"))
            << name;
    }
    EXPECT_TRUE(tools.is_read_only("browser_read_page"));
    EXPECT_TRUE(tools.is_read_only("browser_screenshot"));
    EXPECT_FALSE(tools.is_read_only("browser_click"));
    EXPECT_FALSE(tools.has_tool("browser_start"));
    const auto screenshot = std::find_if(definitions.begin(), definitions.end(),
        [](const ToolDef& definition) { return definition.name == "browser_screenshot"; });
    ASSERT_NE(screenshot, definitions.end());
    EXPECT_EQ(screenshot->parameters["properties"]["canvas_selector"]["type"], "string");
    for (const char* name : {
             "browser_click", "browser_fill", "browser_type",
             "browser_press", "browser_hover", "browser_drag",
             "browser_scroll"}) {
        const auto definition = std::find_if(
            definitions.begin(), definitions.end(),
            [name](const ToolDef& candidate) {
                return candidate.name == name;
        });
        ASSERT_NE(definition, definitions.end()) << name;
        const auto& properties = definition->parameters["properties"];
#ifdef __APPLE__
        ASSERT_TRUE(properties.contains("input_mode")) << name;
        EXPECT_EQ(properties["input_mode"]["enum"],
                  nlohmann::json::array({"synthetic", "native"}))
            << name;
        EXPECT_EQ(properties["input_mode"]["default"], "synthetic") << name;
#else
        EXPECT_FALSE(properties.contains("input_mode")) << name;
#endif
    }
}

#ifdef __linux__
// 触发场景:没有桌面壳,或桌面壳用 WebKitGTK 显示界面(两者都没有内嵌浏览器)。
// 期望行为:一个 browser_* 工具都不注册,不让模型看到用不了的工具。
TEST(AgentBrowserTools, HiddenOnLinuxWithoutChromiumDesktop) {
    const acecode::test_support::ScopedAgentBrowserDesktop desktop(false);
    if (acecode::desktop::read_agent_browser_runtime_manifest()) {
        GTEST_SKIP() << "a desktop with the embedded browser is running";
    }
    ToolExecutor tools;
    register_agent_browser_tools(tools);
    for (const auto& name : agent_browser_tool_names()) {
        EXPECT_FALSE(tools.has_tool(name)) << name;
    }
}
#endif

TEST(AgentBrowserTools, RejectsInvalidCanvasExportsBeforeConnecting) {
    const acecode::test_support::ScopedAgentBrowserDesktop desktop;
    ToolExecutor tools;
    register_agent_browser_tools(tools);
    for (const auto& arguments : {
             nlohmann::json{{"canvas_selector", ""}},
             nlohmann::json{{"canvas_selector", 123}},
             nlohmann::json{{"canvas_selector", std::string(2049, 'a')}},
             nlohmann::json{{"canvas_selector", "#artwork"}, {"full_page", true}}}) {
        const auto result = tools.execute("browser_screenshot", arguments.dump());
        EXPECT_FALSE(result.success);
        EXPECT_EQ(nlohmann::json::parse(result.output)["error"]["code"], "invalid_arguments");
        EXPECT_TRUE(result.attachments.empty());
    }
}

TEST(AgentBrowserTools, DecodesScreenshotPayloadsDefensively) {
    const auto decoded = decode_agent_browser_base64("SGVsbG8=");
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(std::string(decoded->begin(), decoded->end()), "Hello");
    EXPECT_FALSE(decode_agent_browser_base64("not*base64"));
}

TEST(AgentBrowserTools, ReadsPngDimensionsDefensively) {
    std::vector<unsigned char> png(24, 0);
    const unsigned char signature[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
    };
    std::copy(std::begin(signature), std::end(signature), png.begin());
    png[12] = 'I';
    png[13] = 'H';
    png[14] = 'D';
    png[15] = 'R';
    png[18] = 0x02;
    png[19] = 0x80;
    png[22] = 0x01;
    png[23] = 0xE0;

    const auto dimensions = agent_browser_png_dimensions(png);
    ASSERT_TRUE(dimensions.has_value());
    EXPECT_EQ(dimensions->first, 640u);
    EXPECT_EQ(dimensions->second, 480u);

    png[0] = 0;
    EXPECT_FALSE(agent_browser_png_dimensions(png));
}

TEST(AgentBrowserTools, InteractionResultMetadataIsMacOnly) {
    const nlohmann::json base{{"clicked", true}};
#ifdef __APPLE__
    EXPECT_EQ(agent_browser_input_result_metadata(base, "synthetic"),
              nlohmann::json({{"clicked", true},
                              {"input_mode", "synthetic"},
                              {"input_trust", "synthetic"}}));
    EXPECT_EQ(agent_browser_input_result_metadata(base, "native"),
              nlohmann::json({{"clicked", true},
                              {"input_mode", "native"},
                              {"input_trust", "native"}}));
#else
    EXPECT_EQ(agent_browser_input_result_metadata(base, "native"), base);
#endif
}

// 触发场景:AgentLoop 填了 ToolContext 的会话身份 / 没填 / 是子代理。
// 期望行为:有 session_id 时输出 {session_id, workspace_hash, root_session_id},
// 子代理的 root_session_id 指向父会话;没有 session_id(TUI 旧路径或单测直接
// 调用)返回 null,代理请求就不带 owner,Desktop 按未绑定处理。
TEST(AgentBrowserTools, OwnerFromContextFollowsSessionIdentity) {
    ToolContext context;
    EXPECT_TRUE(agent_browser_owner_from_context(context).is_null());

    context.session_id = "20260915-120207-bdf9";
    context.workspace_hash = "68951b50df177045";
    const auto owner = agent_browser_owner_from_context(context);
    ASSERT_TRUE(owner.is_object());
    EXPECT_EQ(owner.value("session_id", ""), "20260915-120207-bdf9");
    EXPECT_EQ(owner.value("workspace_hash", ""), "68951b50df177045");
    EXPECT_EQ(owner.value("root_session_id", ""), "20260915-120207-bdf9");

    context.parent_session_id = "20260915-120000-aaaa";
    const auto child = agent_browser_owner_from_context(context);
    EXPECT_EQ(child.value("session_id", ""), "20260915-120207-bdf9");
    EXPECT_EQ(child.value("root_session_id", ""), "20260915-120000-aaaa");
}

// 回归测试:引入归属前代理请求没有任何会话信息,Desktop 只能把新页设成全局
// active、把省略 page_id 的调用落到全局 active 页(跨会话串页)。
// 触发场景:构造带 / 不带 owner 的代理请求报文。
// 期望行为:owner 是对象时原样透传;null 时报文里根本没有 owner 键(旧 Desktop
// 与旧式请求形态完全一致);timeout 钳到 [100, 120000];params 非对象时归空对象。
TEST(AgentBrowserTools, ProxyRequestCarriesOwnerOnlyWhenBound) {
    const nlohmann::json owner{{"session_id", "s1"}, {"workspace_hash", "w1"}};
    const auto bound = build_agent_browser_proxy_request(
        "token", "claim_page", "", "", nlohmann::json::array(), 5, owner);
    EXPECT_EQ(bound.value("auth_token", ""), "token");
    EXPECT_EQ(bound.value("operation", ""), "claim_page");
    EXPECT_EQ(bound["owner"], owner);
    EXPECT_EQ(bound.value("timeout_ms", 0), 100);
    EXPECT_TRUE(bound["params"].is_object());

    const auto unbound = build_agent_browser_proxy_request(
        "token", "cdp", "browser-1-2", "Runtime.evaluate",
        nlohmann::json{{"expression", "1"}}, 500000, nullptr);
    EXPECT_FALSE(unbound.contains("owner"));
    EXPECT_EQ(unbound.value("page_id", ""), "browser-1-2");
    EXPECT_EQ(unbound.value("method", ""), "Runtime.evaluate");
    EXPECT_EQ(unbound.value("timeout_ms", 0), 120000);
}

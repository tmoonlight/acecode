#include "desktop/agent_browser_page_load.hpp"

#include "desktop/agent_browser_host.hpp"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <string>

// 事件内容与先后顺序取自 Chromium 111、127、159 的实录。

namespace {

using nlohmann::json;
using namespace acecode::desktop;

constexpr const char kFrame[] = "MAIN";

struct Loader {
    AgentBrowserPageLoad load{kFrame};

    AgentBrowserLoadUpdate request(const std::string& id, const std::string& url,
                                   const std::string& frame = kFrame) {
        return load.on_event("Network.requestWillBeSent",
            {{"requestId", id}, {"loaderId", id}, {"type", "Document"}, {"frameId", frame},
             {"request", {{"url", url}}}});
    }
    AgentBrowserLoadUpdate fail(const std::string& id, const std::string& error) {
        return load.on_event("Network.loadingFailed",
                             {{"requestId", id}, {"type", "Document"}, {"errorText", error}});
    }
    AgentBrowserLoadUpdate commit(const std::string& id, const std::string& url,
                                  json extra = json::object()) {
        json frame{{"id", kFrame}, {"loaderId", id}, {"url", url}};
        frame.update(extra);
        return load.on_event("Page.frameNavigated", {{"type", "Navigation"}, {"frame", frame}});
    }
    AgentBrowserLoadUpdate event(const std::string& method) {
        return load.on_event(method, {{"frameId", kFrame}});
    }
    void open(const std::string& id, const std::string& url) {
        request(id, url);
        commit(id, url);
        event("Page.domContentEventFired");
        event("Page.loadEventFired");
        event("Page.frameStoppedLoading");
    }
    const AgentBrowserLoadState& state() const { return load.state(); }
};

} // namespace

TEST(AgentBrowserPageLoad, OrdinaryNavigationShowsThePageOnceItHasContent) {
    Loader page;
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateEmpty);

    const auto started = page.request("1", "http://a/");
    EXPECT_TRUE(started.started);
    EXPECT_FALSE(started.new_document);
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateLoading);
    EXPECT_EQ(page.state().url, "http://a/");
    EXPECT_TRUE(page.state().loading);

    EXPECT_TRUE(page.commit("1", "http://a/").new_document);
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateLoading);
    EXPECT_TRUE(page.event("Page.domContentEventFired").shown);
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateLive);
    EXPECT_TRUE(page.state().loading) << "images and scripts are still loading";
    EXPECT_FALSE(page.event("Page.loadEventFired").changed);
    EXPECT_TRUE(page.event("Page.frameStoppedLoading").changed);
    EXPECT_FALSE(page.state().loading);
}

TEST(AgentBrowserPageLoad, LoadEventMayComeBeforeDomContentLoaded) {
    Loader page;
    page.request("1", "http://a/");
    page.commit("1", "http://a/");
    EXPECT_TRUE(page.event("Page.loadEventFired").shown);
    page.event("Page.frameStoppedLoading");
    EXPECT_FALSE(page.event("Page.domContentEventFired").shown);
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateLive);
    EXPECT_FALSE(page.state().loading);
}

TEST(AgentBrowserPageLoad, RedirectsOnlyChangeTheAddress) {
    Loader page;
    page.request("1", "http://a/");
    EXPECT_FALSE(page.request("1", "http://b/").started);
    EXPECT_EQ(page.state().url, "http://b/");
    page.commit("1", "http://b/", {{"urlFragment", "#top"}});
    EXPECT_EQ(page.state().url, "http://b/#top");
}

// 下载、204、被用户停掉都报 ERR_ABORTED,网页没有动。
TEST(AgentBrowserPageLoad, AbortedNavigationRestoresThePage) {
    Loader page;
    page.open("1", "http://a/");
    page.request("2", "http://a/file.zip");
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateLoading);
    EXPECT_TRUE(page.fail("2", "net::ERR_ABORTED").changed);
    EXPECT_EQ(page.state().url, "http://a/");
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateLive);
    EXPECT_FALSE(page.state().loading);
    EXPECT_FALSE(page.fail("2", "net::ERR_ABORTED").changed) << "the browser reports it twice";
}

TEST(AgentBrowserPageLoad, FailureIsReportedWhicheverEventComesFirst) {
    const json error_page{{"unreachableUrl", "http://nowhere/"}};
    for (const bool failure_first : {true, false}) {
        Loader page;
        page.open("1", "http://a/");
        page.request("2", "http://nowhere/");
        if (failure_first) page.fail("2", "net::ERR_NAME_NOT_RESOLVED");
        EXPECT_TRUE(page.commit("9", "chrome-error://chromewebdata/", error_page).new_document);
        if (!failure_first) page.fail("2", "net::ERR_NAME_NOT_RESOLVED");
        // 错误页自己也会"加载完成",不能因此把它显示出来。
        page.event("Page.domContentEventFired");
        page.event("Page.loadEventFired");
        page.event("Page.frameStoppedLoading");
        EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateNavigationError);
        EXPECT_EQ(page.state().failure_kind, "name_not_resolved");
        EXPECT_EQ(page.state().url, "http://nowhere/");
        EXPECT_FALSE(page.state().loading);
    }
}

TEST(AgentBrowserPageLoad, OlderRequestCannotOverrideANewerOne) {
    Loader page;
    page.open("1", "http://a/");
    page.request("2", "http://slow/");
    page.request("3", "http://b/");
    EXPECT_FALSE(page.fail("2", "net::ERR_ABORTED").changed);
    EXPECT_EQ(page.state().url, "http://b/");
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateLoading);
    // 第三个也被取消:回到最后一个真正显示过的页面。
    page.fail("3", "net::ERR_ABORTED");
    EXPECT_EQ(page.state().url, "http://a/");
}

TEST(AgentBrowserPageLoad, FramesInsideThePageDoNotMatter) {
    Loader page;
    page.open("1", "http://a/");
    EXPECT_FALSE(page.request("2", "http://ad/", "CHILD").changed);
    EXPECT_FALSE(page.load.on_event("Page.frameNavigated",
        {{"frame", {{"id", "CHILD"}, {"parentId", kFrame}, {"url", "http://ad/"}}}}).changed);
    EXPECT_FALSE(page.load.on_event("Page.frameStoppedLoading", {{"frameId", "CHILD"}}).changed);
    EXPECT_EQ(page.state().url, "http://a/");
}

TEST(AgentBrowserPageLoad, AddressChangeWithoutANewDocument) {
    Loader page;
    page.open("1", "http://a/");
    const auto update = page.load.on_event("Page.navigatedWithinDocument",
                                           {{"frameId", kFrame}, {"url", "http://a/#b"}});
    EXPECT_TRUE(update.same_document);
    EXPECT_FALSE(update.new_document);
    EXPECT_EQ(page.state().url, "http://a/#b");
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateLive);
}

// 前进后退从缓存恢复整页时没有请求,也不会再有加载完成的事件。
TEST(AgentBrowserPageLoad, PageRestoredFromTheBackForwardCacheIsShownAtOnce) {
    Loader page;
    page.open("1", "http://a/");
    page.open("2", "http://b/");
    const auto update = page.load.on_event("Page.frameNavigated",
        {{"type", "BackForwardCacheRestore"},
         {"frame", {{"id", kFrame}, {"loaderId", "1"}, {"url", "http://a/"}}}});
    EXPECT_TRUE(update.new_document);
    EXPECT_TRUE(update.shown);
    EXPECT_EQ(page.state().url, "http://a/");
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateLive);
    EXPECT_FALSE(page.state().loading);
}

TEST(AgentBrowserPageLoad, BlankPageIsTheNewTabPage) {
    Loader page;
    page.open("1", "http://a/");
    page.commit("2", "about:blank");
    page.event("Page.loadEventFired");
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateEmpty);
    EXPECT_FALSE(page.state().loading);
}

TEST(AgentBrowserPageLoad, CrashKeepsTheReasonAndReloadingRecovers) {
    Loader page;
    page.open("1", "http://a/");
    // 同一次退出有两条事件,先后不定,只有一条带原因。
    page.load.on_event("Target.targetCrashed", {{"targetId", kFrame}, {"status", "oom"}});
    EXPECT_TRUE(page.load.on_event("Inspector.targetCrashed", json::object()).new_document);
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateProcessFailed);
    EXPECT_EQ(page.state().failure_kind, "out_of_memory");
    EXPECT_EQ(page.state().url, "http://a/");
    page.open("2", "http://a/");
    EXPECT_EQ(page.state().content_state, kAgentBrowserContentStateLive);
    EXPECT_TRUE(page.state().failure_kind.empty());

    page.load.on_event("Inspector.targetCrashed", json::object());
    EXPECT_EQ(page.state().failure_kind, "render_process_exited");
}

TEST(AgentBrowserPageLoad, NetworkErrorsMapToTheKindsTheInterfaceKnows) {
    EXPECT_EQ(agent_browser_net_error_kind("net::ERR_CERT_DATE_INVALID"), "certificate");
    EXPECT_EQ(agent_browser_net_error_kind("net::ERR_SSL_PROTOCOL_ERROR"), "secure_connection_failed");
    EXPECT_EQ(agent_browser_net_error_kind("net::ERR_CONNECTION_REFUSED"), "cannot_connect");
    EXPECT_EQ(agent_browser_net_error_kind("net::ERR_CONNECTION_TIMED_OUT"), "timeout");
    EXPECT_EQ(agent_browser_net_error_kind("net::ERR_CONNECTION_RESET"), "connection_reset");
    EXPECT_EQ(agent_browser_net_error_kind("net::ERR_INTERNET_DISCONNECTED"), "disconnected");
    EXPECT_EQ(agent_browser_net_error_kind("net::ERR_TOO_MANY_REDIRECTS"), "redirect_failed");
    EXPECT_EQ(agent_browser_net_error_kind("net::ERR_SOMETHING_NEW"), "unexpected");
    EXPECT_EQ(agent_browser_net_error_kind(""), "unexpected");
}

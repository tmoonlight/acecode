// 场景:详情面板拉出成面板窗口,内嵌浏览器页签跟着过去。原生视图同一时刻只挂在一个
// 窗口里;这里覆盖「布局来自哪个窗口时搬不搬、忽略不忽略」与面板窗口关闭时的收回。
#include <gtest/gtest.h>
#include "desktop/agent_browser_host.hpp"
#include "desktop/agent_browser_surface_window.hpp"

namespace {

using acecode::desktop::AgentBrowserBounds;
using acecode::desktop::AgentBrowserSurfaceWindow;
using acecode::desktop::agent_browser_layout_is_stale;

int g_main_window_storage = 0;
int g_panel_window_storage = 0;
int g_other_panel_storage = 0;
void* const kMain = &g_main_window_storage;
void* const kPanel = &g_panel_window_storage;
void* const kOtherPanel = &g_other_panel_storage;

TEST(AgentBrowserSurfaceWindow, StartsInTheMainWindow) {
    AgentBrowserSurfaceWindow surface(kMain);
    EXPECT_EQ(surface.current(), kMain);
    EXPECT_TRUE(surface.in_main());
    // 主页面发来的布局不带窗口(空 = 主窗口),原地应用。
    const auto route = surface.route_layout(nullptr, true);
    EXPECT_TRUE(route.apply);
    EXPECT_FALSE(route.move);
}

TEST(AgentBrowserSurfaceWindow, VisibleLayoutFromAnotherWindowMovesTheSurface) {
    AgentBrowserSurfaceWindow surface(kMain);
    const auto route = surface.route_layout(kPanel, true);
    EXPECT_TRUE(route.apply);
    EXPECT_TRUE(route.move);
    EXPECT_EQ(route.target, kPanel);
    surface.moved(route.target);
    EXPECT_EQ(surface.current(), kPanel);
    EXPECT_FALSE(surface.in_main());
    // 之后同一个面板窗口的布局原地应用。
    EXPECT_FALSE(surface.route_layout(kPanel, true).move);
    EXPECT_TRUE(surface.route_layout(kPanel, false).apply);
}

TEST(AgentBrowserSurfaceWindow, HiddenLayoutFromANonOwnerIsIgnored) {
    AgentBrowserSurfaceWindow surface(kMain);
    surface.moved(kPanel);
    // 主页面卸载浏览器面板时送来的「不显示」不能把面板窗口里正在看的页面藏掉。
    const auto route = surface.route_layout(nullptr, false);
    EXPECT_FALSE(route.apply);
    EXPECT_FALSE(route.move);
    EXPECT_FALSE(surface.accepts_hide(nullptr));
    EXPECT_FALSE(surface.accepts_hide(kMain));
    EXPECT_TRUE(surface.accepts_hide(kPanel));
    EXPECT_EQ(surface.current(), kPanel);
}

TEST(AgentBrowserSurfaceWindow, DockingBackIsAVisibleLayoutFromTheMainWindow) {
    AgentBrowserSurfaceWindow surface(kMain);
    surface.moved(kPanel);
    const auto route = surface.route_layout(nullptr, true);
    EXPECT_TRUE(route.apply);
    EXPECT_TRUE(route.move);
    EXPECT_EQ(route.target, kMain);
    surface.moved(nullptr);
    EXPECT_TRUE(surface.in_main());
}

TEST(AgentBrowserSurfaceWindow, ReleaseReturnsOnlyFromTheOwningPanel) {
    AgentBrowserSurfaceWindow surface(kMain);
    // 原生视图在主窗口:关哪个面板窗口都不用搬。
    EXPECT_FALSE(surface.release(kPanel));
    EXPECT_FALSE(surface.release(nullptr));
    EXPECT_FALSE(surface.release(kMain));

    surface.moved(kPanel);
    EXPECT_FALSE(surface.release(kOtherPanel));
    EXPECT_EQ(surface.current(), kPanel);
    EXPECT_TRUE(surface.release(kPanel));
    EXPECT_TRUE(surface.in_main());
    // 第二次(WM_DESTROY 兜底)什么都不做。
    EXPECT_FALSE(surface.release(kPanel));
}

TEST(AgentBrowserSurfaceWindow, LayoutRevisionsCompareOnlyWithinOneWindow) {
    AgentBrowserBounds previous;
    previous.layout_revision = 200;
    previous.surface_window = nullptr;
    AgentBrowserBounds incoming;
    incoming.layout_revision = 100;
    incoming.surface_window = nullptr;
    EXPECT_TRUE(agent_browser_layout_is_stale(incoming, previous));
    // 另一个窗口的页面各自计数:不比较。
    incoming.surface_window = kPanel;
    EXPECT_FALSE(agent_browser_layout_is_stale(incoming, previous));
    previous.surface_window = kPanel;
    EXPECT_TRUE(agent_browser_layout_is_stale(incoming, previous));
    incoming.layout_revision = 300;
    EXPECT_FALSE(agent_browser_layout_is_stale(incoming, previous));
    // revision 为 0 的旧协议从不算过期。
    incoming.layout_revision = 0;
    EXPECT_FALSE(agent_browser_layout_is_stale(incoming, previous));
}

} // namespace

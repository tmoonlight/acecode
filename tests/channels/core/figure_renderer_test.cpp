// 覆盖 channels/core/figure_renderer 的纯逻辑部分(真正启动浏览器截图在端到端验收里做):
//   1. 渲染页取源码的一次性登记:登记后能取到,忘掉后取不到
//   2. 启动无头浏览器的参数:独立的用户目录、截图位置、窗口与缩放,地址放在最后
//   3. 配置里指定的浏览器存在时优先用它

#include <gtest/gtest.h>

#include "channels/core/figure_renderer.hpp"
#include "test_support/channels/test_support.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace acecode::channels::core {
namespace {

// 场景:渲染页按 token 取图的源码。期望:取到的是登记时的类型与源码,并记下「已取过」;
// 忘掉之后、或 token 不存在时取不到。
// 「已取过」用来认出打开的不是渲染页:旧网页没有 visual-render.html 时浏览器截到的是首页,
// 那张图从没取过源码,不能当图发出去。
TEST(FigureRenderer, SourcesAreHandedOutByToken) {
    const auto token = register_figure_source("mermaid", "graph TD; A-->B");
    EXPECT_GE(token.size(), 16u);
    const auto found = find_figure_source(token);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->value("kind", ""), "mermaid");
    EXPECT_EQ(found->value("source", ""), "graph TD; A-->B");
    EXPECT_TRUE(figure_source_fetched(token));
    forget_figure_source(token);
    EXPECT_FALSE(find_figure_source(token).has_value());
    EXPECT_FALSE(figure_source_fetched(token));
    EXPECT_FALSE(find_figure_source("no-such-token").has_value());
}

// 场景:为一次渲染拼浏览器参数。期望:无头模式、临时用户目录、2 倍缩放、截图写到指定文件,地址是最后一个参数。
// 回归:没有 --disable-features=IsolateSandboxedIframes 时,新版无头 Edge 截出来的 visual 图整张空白
// (沙箱 iframe 在单独进程里,虚拟时间截图时没画出来),mermaid 图不受影响。
TEST(FigureRenderer, BrowserArgumentsAreHeadlessAndIsolated) {
    const auto args = render_browser_args("http://127.0.0.1:1234/visual-render.html#token=t", "C:/tmp/p", "C:/tmp/f.png",
                                          760, 2400, 2.0);
    const auto has = [&args](const std::string& value) { return std::find(args.begin(), args.end(), value) != args.end(); };
    EXPECT_TRUE(has("--headless=new"));
    EXPECT_TRUE(has("--user-data-dir=C:/tmp/p"));
    EXPECT_TRUE(has("--screenshot=C:/tmp/f.png"));
    EXPECT_TRUE(has("--window-size=760,2400"));
    EXPECT_TRUE(has("--force-device-scale-factor=2"));
    EXPECT_TRUE(has("--disable-features=IsolateSandboxedIframes"));
    EXPECT_EQ(args.back(), "http://127.0.0.1:1234/visual-render.html#token=t");
}

// 场景:配置里填了一个存在的浏览器路径;另一次填的路径不存在。
// 期望:前者直接用它;后者不会返回那个不存在的路径(退回自动查找,找不到时为空)。
TEST(FigureRenderer, ConfiguredBrowserWinsWhenItExists) {
    const auto dir = channels::test::temporary("figure-browser");
    std::filesystem::create_directories(dir);
    const auto fake = dir / "browser.exe";
    std::ofstream(fake, std::ios::binary) << "stub";
    EXPECT_EQ(find_render_browser(path_to_utf8(fake)), path_to_utf8(fake));
    EXPECT_NE(find_render_browser(path_to_utf8(dir / "missing.exe")), path_to_utf8(dir / "missing.exe"));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

} // namespace
} // namespace acecode::channels::core

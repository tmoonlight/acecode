#pragma once

// 把回复里的 visual / mermaid 图画成 PNG,作为图片消息发给 IM(docs/channel-platform-plugin.md
// 「Rich messages」的 image 卡片)。
//
// 做法:用本机已装的 Chromium 系浏览器(Windows 自带 Edge,其它系统找 Chrome / Edge / Chromium)
// 的无头模式打开 daemon 提供的渲染页 /visual-render.html,截一张 2 倍图。渲染页复用 Web 画图的
// 隔离框与运行时,所以和 ACECode 网页里看到的一样;图的源码经一次性、60 秒内有效的本机地址
// /api/visual-render/<token> 交给渲染页,不进命令行。每次渲染用一个临时的浏览器用户目录
// (不碰用户自己的浏览器),一次只渲染一张。找不到浏览器、超时或截图失败时返回错误,
// 调用方退回占位文字。

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace acecode::channels::core {

struct FigureRenderResult {
    bool ok = false;
    std::string png;
    double scale = 1.0;  // 截图的设备缩放
    std::string error;
};

// 渲染一张图:kind 为 visual / mermaid,source 为代码块里的源码。
using FigureRenderFn = std::function<FigureRenderResult(const std::string& kind, const std::string& source)>;

struct FigureRendererOptions {
    std::function<std::string()> base_url;          // daemon 本机地址,如 http://127.0.0.1:28080
    std::function<std::string()> browser_override;  // 配置里指定的浏览器;空 = 自动找
    std::filesystem::path work_dir;                 // 临时浏览器用户目录与截图放在这里
    std::chrono::milliseconds timeout{std::chrono::seconds(20)};
    int width_css = 760;                            // 与对话正文宽度相近
    int height_css = 2400;                          // 截图窗口高度;下方空白随后裁掉
    double scale = 2.0;
};

class FigureRenderer {
public:
    explicit FigureRenderer(FigureRendererOptions options);
    FigureRenderResult render(const std::string& kind, const std::string& source);

private:
    FigureRendererOptions options_;
    std::mutex mu_;  // 一次只渲染一张
};

// 渲染页取源码用的一次性登记(进程级)。register 返回 token;find 在 60 秒内可用,并记下「已取过」。
std::string register_figure_source(const std::string& kind, const std::string& source);
std::optional<nlohmann::json> find_figure_source(const std::string& token);
// 渲染页取过这张图的源码没有。截图后没取过,说明浏览器打开的不是渲染页(网页版本里没有它,
// 退回成了首页),那张截图不能当图发出去。
bool figure_source_fetched(const std::string& token);
void forget_figure_source(const std::string& token);

// 可用的浏览器:override 非空且存在就用它,否则按平台的常见位置找。找不到返回空。
std::string find_render_browser(const std::string& override_path);
// 启动无头浏览器的参数(不含程序本身),单独露出来便于测试。
std::vector<std::string> render_browser_args(const std::string& url, const std::filesystem::path& profile,
                                             const std::filesystem::path& screenshot, int width_css, int height_css,
                                             double scale);

} // namespace acecode::channels::core

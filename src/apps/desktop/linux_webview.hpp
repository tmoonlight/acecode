#pragma once

// Linux 主窗口的网页控件:Chromium 或 WebKitGTK。成员函数与 webview::webview 同名同义,
// WebHost 里三个平台共用的代码不用区分。

#include "linux_chromium_webview.hpp"
#include "linux_webkit_lazy.hpp"

#include <webview/webview.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace acecode::desktop {

class LinuxWebview {
public:
    explicit LinuxWebview(bool debug)
        : chromium_(LinuxChromiumWebview::create(debug)),
          webkit_(chromium_ ? nullptr : create_webkit(debug)) {}

    // 两种内核都用不了时抛 Error(主程序据此改用系统浏览器打开界面)。
    template <typename Error>
    static std::unique_ptr<LinuxWebview> create(bool debug) {
        try {
            return std::make_unique<LinuxWebview>(debug);
        } catch (const webview::exception& error) {
            throw Error(error.what());
        }
    }

    LinuxWebview(const LinuxWebview&) = delete;
    LinuxWebview& operator=(const LinuxWebview&) = delete;

    // 用 WebKitGTK 时为空。
    LinuxChromiumWebview* chromium() const { return chromium_.get(); }

    webview::result<void*> window() {
        if (chromium_) return chromium_->window();
        return webkit_->window();
    }
    // WebKitWebView*;用 Chromium 时没有,返回错误。
    webview::result<void*> widget() {
        if (chromium_) return webview::error_info{WEBVIEW_ERROR_INVALID_STATE};
        return webkit_->widget();
    }

    void set_title(const std::string& title) {
        chromium_ ? chromium_->set_title(title) : (void)webkit_->set_title(title);
    }
    void set_size(int width, int height, webview_hint_t hints) {
        chromium_ ? chromium_->set_size(width, height)
                  : (void)webkit_->set_size(width, height, hints);
    }
    void navigate(const std::string& url) {
        chromium_ ? chromium_->navigate(url) : (void)webkit_->navigate(url);
    }
    void init(const std::string& js) { chromium_ ? chromium_->init(js) : (void)webkit_->init(js); }
    void eval(const std::string& js) { chromium_ ? chromium_->eval(js) : (void)webkit_->eval(js); }
    void dispatch(std::function<void()> task) {
        chromium_ ? chromium_->dispatch(std::move(task)) : (void)webkit_->dispatch(std::move(task));
    }
    void run() { chromium_ ? chromium_->run() : (void)webkit_->run(); }
    void terminate() { chromium_ ? chromium_->terminate() : (void)webkit_->terminate(); }

    void bind(const std::string& name, std::function<std::string(std::string)> handler) {
        if (!chromium_) {
            webkit_->bind(name, std::move(handler));
            return;
        }
        chromium_->bind(name, [view = chromium_.get(), handler = std::move(handler)](
                                  const std::string& id, const std::string& args) {
            view->resolve(id, 0, handler(args));
        });
    }
    void bind(const std::string& name,
              std::function<void(std::string, std::string, void*)> handler, void* argument) {
        if (!chromium_) {
            webkit_->bind(name, std::move(handler), argument);
            return;
        }
        chromium_->bind(name, [handler = std::move(handler), argument](
                                  const std::string& id, const std::string& args) {
            handler(id, args, argument);
        });
    }
    void resolve(const std::string& id, int status, const std::string& result) {
        chromium_ ? chromium_->resolve(id, status, result)
                  : (void)webkit_->resolve(id, status, result);
    }

private:
    static std::unique_ptr<webview::webview> create_webkit(bool debug) {
        if (!load_webkitgtk()) {
            throw webview::exception{WEBVIEW_ERROR_MISSING_DEPENDENCY,
                                     "neither a recent Chromium nor WebKitGTK is installed"};
        }
        return std::make_unique<webview::webview>(debug, nullptr);
    }

    std::unique_ptr<LinuxChromiumWebview> chromium_;
    std::unique_ptr<webview::webview> webkit_;
};

} // namespace acecode::desktop

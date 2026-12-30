#include "agent_browser_host_linux.hpp"

#include "agent_browser_host_common.hpp"
#include "agent_browser_page_scripts.hpp"
#include "ipc/agent_browser_runtime.hpp"

#include "utils/logger.hpp"

#include <algorithm>
#include <utility>

namespace acecode::desktop {
using namespace agent_browser_common;
using nlohmann::json;

namespace {

constexpr const char kAnnotationWorld[] = "acecode-page-annotations-v1";
constexpr const char kTitleWorld[] = "acecode-page-title";
constexpr const char kTitleBinding[] = "acecodeReportTitle";

// 协议没有标题变化的事件。在隔离世界里盯着,网页看不到也改不了。
constexpr const char kTitleObserver[] = R"JS(if (window === window.top) {
  let last;
  const report = () => {
    if (document.title === last) return;
    last = document.title;
    acecodeReportTitle([...last].slice(0, 512).join(''));
  };
  new MutationObserver(report).observe(document, { subtree: true, childList: true, characterData: true });
  report();
})JS";

constexpr unsigned int kRetryDelayMs = 30;

json parse_object(const std::string& text) {
    auto value = json::parse(text, nullptr, false);
    return value.is_object() ? value : json::object();
}

// 每条网络事件都解析一遍没有必要,只看用得到的。
bool is_load_event(const std::string& method) {
    static const char* const kMethods[] = {
        "Network.requestWillBeSent", "Network.loadingFailed", "Page.frameNavigated",
        "Page.domContentEventFired", "Page.loadEventFired", "Page.frameStoppedLoading",
        "Page.navigatedWithinDocument", "Inspector.targetCrashed", "Target.targetCrashed",
    };
    return std::any_of(std::begin(kMethods), std::end(kMethods),
                       [&method](const char* name) { return method == name; });
}

// 与 Windows 版记录的格式相同。返回空串表示不是控制台事件或没有内容。
std::string console_entry(const std::string& method, const json& event) {
    if (method == "Runtime.consoleAPICalled") {
        const std::string level = event.value("type", "log");
        std::string message;
        for (const auto& argument : event.value("args", json::array())) {
            if (!message.empty()) message.push_back(' ');
            message += cdp_remote_object_text(argument);
        }
        return "[" + level + "] " + (message.empty() ? "console." + level : message);
    }
    if (method == "Runtime.exceptionThrown") {
        const auto details = event.value("exceptionDetails", json::object());
        std::string message = details.value("text", "Uncaught exception");
        if (details.contains("exception") && details["exception"].is_object()) {
            const auto description = cdp_remote_object_text(details["exception"]);
            if (!description.empty() && description != message) message += ": " + description;
        }
        return "[error] " + message;
    }
    if (method == "Log.entryAdded") {
        const auto entry = event.value("entry", json::object());
        std::string message = entry.value("text", "");
        const std::string url = entry.value("url", "");
        if (!url.empty()) message += " (" + url + ")";
        return "[" + entry.value("level", "info") + "] " + message;
    }
    return {};
}

} // namespace

void AgentBrowserHost::Impl::create_view(const PagePtr& page) {
    page->store = agent_browser_cookie_store_key(cookie_mode, page->state.owner);
    if (page->store.kind == AgentBrowserCookieStoreKind::UntilQuit) ensure_until_quit_keepalive();
    page->seed_from = prepare_store(page->store);
    const auto profile = profiles.directory(page->store);
    if (profile.empty()) {
        page_failed(page, "failed to create the Agent Browser profile");
        return;
    }
    webview->create_view(profile, [weak = weak_from_this(), weak_page = std::weak_ptr<Page>(page),
                                   generation = ++page->generation](
                                      std::shared_ptr<LinuxChromiumView> view) {
        const auto self = weak.lock();
        const auto current = weak_page.lock();
        if (!self || !current || current->closing || current->generation != generation) return;
        if (view) {
            self->start_page(current, std::move(view));
        } else {
            self->page_failed(current, "the browser did not open a page");
        }
    });
}

void AgentBrowserHost::Impl::start_page(const PagePtr& page,
                                        std::shared_ptr<LinuxChromiumView> view) {
    const auto weak = weak_from_this();
    const std::weak_ptr<Page> weak_page = page;
    // 视图关掉时处理函数一起清掉,但清之前可能正在回调里,所以仍要核对页面还在不在。
    const auto with_page = [weak, weak_page](const std::function<void(Impl&, const PagePtr&)>& run) {
        const auto self = weak.lock();
        const auto current = weak_page.lock();
        if (self && current && !current->closing) run(*self, current);
    };
    page->load = AgentBrowserPageLoad(view->target_id());
    page->starting = view;
    view->set_event_handler([with_page](const std::string& method, const std::string& params) {
        with_page([&method, &params](Impl& self, const PagePtr& current) {
            self.on_page_event(current, method, params);
        });
    });
    // 不开新窗口,在当前页打开(与另外两个平台相同)。
    view->set_new_window_handler([with_page](const std::string& url) {
        with_page([&url](Impl& self, const PagePtr& current) {
            self.navigate(current->id, url, nullptr);
        });
    });
    // 视图正在自己的回调里,等它返回再收尾。
    view->set_closed_handler([with_page, dispatch = dispatch_handler] {
        dispatch([with_page] {
            with_page([](Impl& self, const PagePtr& current) {
                self.close_page(current->id, nullptr, nullptr);
            });
        });
    });
    const auto send = [&view](const char* method, const json& params) {
        view->send_command(method, params.dump(), [method](bool ok, const std::string& result) {
            if (!ok) LOG_WARN(std::string("[agent-browser] ") + method + ": " + result);
        });
    };
    // 只要事件,不需要浏览器替我们保存响应内容。
    send("Network.enable", {{"maxTotalBufferSize", 0}, {"maxResourceBufferSize", 0}});
    send("Inspector.enable", json::object());
    send("Log.enable", json::object());
    // 开发用的宽松浏览器:证书问题一律放行(docs/agent-browser.md)。
    send("Security.setIgnoreCertificateErrors", {{"ignore", true}});
    send("Runtime.addBinding", {{"name", kTitleBinding}, {"executionContextName", kTitleWorld}});
    send("Page.addScriptToEvaluateOnNewDocument",
         {{"source", kTitleObserver}, {"worldName", kTitleWorld}});
    send("Runtime.enable", json::object());
}

void AgentBrowserHost::Impl::page_ready(const PagePtr& page) {
    page->webview = std::move(page->starting);
    page->webview->move_to_window(surface.current());
    page->starting.reset();
    // 视图自带的初始页不算历史。
    page->webview->send_command("Page.resetNavigationHistory", "{}");
    if (page->drawing_while_hidden) page->webview->set_drawing_while_hidden(true);
    update_page(page, [](AgentBrowserState& state) {
        state.ready = true;
        state.error.clear();
    });
    apply_bounds(page);
    LOG_INFO("[agent-browser] page ready: " + page->id + " (store " + page->store.id() + ")");
    if (!page->restore_url.empty()) {
        page->webview->send_command("Page.navigate",
                                    json{{"url", std::exchange(page->restore_url, {})}}.dump());
    }
    for (auto& command : std::exchange(page->queued, {})) {
        run_agent_command(page, command.method, command.params, command.pending);
    }
}

void AgentBrowserHost::Impl::page_failed(const PagePtr& page, const std::string& message) {
    LOG_ERROR("[agent-browser] " + page->id + ": " + message);
    update_page(page, [&message](AgentBrowserState& state) {
        state.ready = false;
        state.loading = false;
        state.error = message;
    });
    for (auto& command : std::exchange(page->queued, {})) {
        finish_proxy_call(command.pending,
                          {{"ok", false}, {"page_id", page->id}, {"error", message}});
    }
}

void AgentBrowserHost::Impl::close_view(const PagePtr& page) {
    page->annotations.requests.stop();
    page->annotations.suspend();
    ++page->generation;
    for (auto* view : {&page->webview, &page->starting}) {
        if (*view) (*view)->close();
        view->reset();
    }
}

void AgentBrowserHost::Impl::rebuild_page(const PagePtr& page) {
    if (page->closing) return;
    // 还没建好就又要换:沿用上一次记下的地址。
    if (page->restore_url.empty() && page->state.url != "about:blank") {
        page->restore_url = page->state.url;
    }
    close_view(page);
    page->annotations.replace_document();
    page->back_entry = page->forward_entry = 0;
    ++page->selection_generation;
    const bool restoring = !page->restore_url.empty();
    update_page(page, [&page, restoring](AgentBrowserState& state) {
        state.page_annotations_json = page->annotations.snapshot().dump();
        state.ready = false;
        state.loading = restoring;
        state.visible = false;
        state.can_go_back = false;
        state.can_go_forward = false;
        state.element_selection_active = false;
        state.failure_kind.clear();
        state.error.clear();
        state.content_state =
            restoring ? kAgentBrowserContentStateLoading : kAgentBrowserContentStateEmpty;
    });
    create_view(page);
}

void AgentBrowserHost::Impl::on_page_event(const PagePtr& page, const std::string& method,
                                           const std::string& params_json) {
    if (is_load_event(method)) {
        const auto update = page->load.on_event(method, parse_object(params_json));
        if (page->starting) {
            // 启动过程不往外报。要等初始的空白页加载完,刚换文档那一刻浏览器不接受命令。
            if (method != "Page.loadEventFired" || page->load.loader_id().empty()) return;
            if (page->seed_from.empty()) {
                page_ready(page);
                return;
            }
            seed_cookies(std::exchange(page->seed_from, {}), page->starting,
                [weak = weak_from_this(), weak_page = std::weak_ptr<Page>(page),
                 generation = page->generation] {
                    const auto self = weak.lock();
                    const auto current = weak_page.lock();
                    if (self && current && current->starting && current->generation == generation) {
                        self->page_ready(current);
                    }
                });
            return;
        }
        if (update.changed) apply_load(page, update);
        if (update.shown || update.same_document || method == "Page.loadEventFired") {
            refresh_history(page);
        }
        return;
    }
    if (page->starting) return;
    if (method == "Runtime.bindingCalled") {
        const auto params = parse_object(params_json);
        if (params.value("name", "") == kTitleBinding) set_title(page, params.value("payload", ""));
        return;
    }
    if (method == "Runtime.consoleAPICalled" || method == "Runtime.exceptionThrown" ||
        method == "Log.entryAdded") {
        append_console_log(page, console_entry(method, parse_object(params_json)));
    }
}

void AgentBrowserHost::Impl::apply_load(const PagePtr& page, const AgentBrowserLoadUpdate& update) {
    if (update.started) page->annotations.suspend();
    if (update.new_document) {
        page->annotations.replace_document();
        page->console_logs.clear();
        ++page->selection_generation;
    }
    const auto& load = page->load.state();
    const bool reached_page = load.content_state == kAgentBrowserContentStateLoading ||
                              load.content_state == kAgentBrowserContentStateLive;
    if (update.new_document && !reached_page &&
        load.content_state != kAgentBrowserContentStateEmpty) {
        append_console_log(page, "[browser] " + load.error);
    }
    update_page(page, [&page, &load, &update](AgentBrowserState& state) {
        state.url = load.url;
        state.content_state = load.content_state;
        state.failure_kind = load.failure_kind;
        state.error = load.error;
        state.loading = load.loading;
        if (update.new_document) {
            state.title = kAgentBrowserDefaultTitle;
            state.favicon.clear();
            state.element_selection_active = false;
            state.page_annotations_json = page->annotations.snapshot().dump();
        }
    });
    if (update.shown || update.same_document) refresh_favicon(page);
    apply_bounds(page);
}

void AgentBrowserHost::Impl::append_console_log(const PagePtr& page, const std::string& entry) {
    if (entry.empty()) return;
    auto& logs = page->console_logs;
    logs.push_back(clip_agent_browser_text(entry, kAgentBrowserMaxConsoleEntryBytes));
    if (logs.size() > kAgentBrowserMaxConsoleEntries) logs.erase(logs.begin());
    // 浏览器会一直留着打印过的对象。
    if (++page->console_total % kAgentBrowserMaxConsoleEntries == 0) {
        page->webview->send_command("Runtime.discardConsoleEntries", "{}");
    }
}

void AgentBrowserHost::Impl::set_title(const PagePtr& page, const std::string& title) {
    const auto& content = page->state.content_state;
    if (content != kAgentBrowserContentStateLive && content != kAgentBrowserContentStateLoading) return;
    update_page(page, [&title](AgentBrowserState& state) {
        state.title = agent_browser_title_or_default(title);
    });
    refresh_favicon(page);
}

void AgentBrowserHost::Impl::refresh_history(const PagePtr& page, int attempts) {
    page->webview->send_command("Page.getNavigationHistory", "{}",
        [weak = weak_from_this(), weak_page = std::weak_ptr<Page>(page), attempts](
            bool ok, const std::string& result) {
            const auto self = weak.lock();
            const auto current = weak_page.lock();
            if (!self || !current || !current->webview) return;
            if (!ok) {
                // 刚换过文档的一小段时间里浏览器不接受页面命令(整页从缓存恢复时必然遇到)。
                if (attempts <= 1) return;
                run_later(kRetryDelayMs, [weak, weak_page, attempts] {
                    const auto retried = weak.lock();
                    const auto page = weak_page.lock();
                    if (retried && page && page->webview) retried->refresh_history(page, attempts - 1);
                });
                return;
            }
            const auto history = parse_object(result);
            const auto entries = history.value("entries", json::array());
            const int index = history.value("currentIndex", 0);
            // 新页签一开始的空白页由界面画,不算能退回去的一页。
            const int first = !entries.empty() && entries[0].value("url", "") == "about:blank" ? 1 : 0;
            const auto entry_id = [&entries, first](int position) {
                return position >= first && position < static_cast<int>(entries.size())
                    ? entries[position].value("id", 0) : 0;
            };
            current->back_entry = entry_id(index - 1);
            current->forward_entry = entry_id(index + 1);
            const bool back = current->back_entry != 0;
            const bool forward = current->forward_entry != 0;
            if (current->state.can_go_back == back && current->state.can_go_forward == forward) return;
            self->update_page(current, [back, forward](AgentBrowserState& state) {
                state.can_go_back = back;
                state.can_go_forward = forward;
            });
        });
}

void AgentBrowserHost::Impl::refresh_favicon(const PagePtr& page) {
    if (page->state.content_state != kAgentBrowserContentStateLive) return;
    const json params{{"expression", agent_browser_favicon_expression()},
                      {"awaitPromise", true}, {"returnByValue", true}};
    page->webview->send_command("Runtime.evaluate", params.dump(),
        [weak = weak_from_this(), weak_page = std::weak_ptr<Page>(page),
         loader = page->load.loader_id()](bool ok, const std::string& result) {
            const auto self = weak.lock();
            const auto current = weak_page.lock();
            if (!ok || !self || !current || current->load.loader_id() != loader) return;
            const auto remote = parse_object(result).value("result", json::object());
            const auto value = remote.find("value");
            auto favicon = value != remote.end() && value->is_string()
                ? value->get<std::string>() : std::string();
            if (!valid_agent_browser_favicon(favicon)) favicon.clear();
            if (current->state.favicon == favicon) return;
            self->update_page(current, [&favicon](AgentBrowserState& state) {
                state.favicon = favicon;
            });
        });
}

bool AgentBrowserHost::Impl::navigate(const std::string& page_id, const std::string& input,
                                      std::string* error) {
    const auto page = find_page(page_id);
    if (!page || !page->webview) {
        assign_error(error, "Agent Browser page is still starting");
        return false;
    }
    std::string invalid;
    const auto url = normalize_agent_browser_url(input, &invalid);
    if (!url) {
        assign_error(error, invalid);
        return false;
    }
    page->webview->send_command("Page.navigate", json{{"url", *url}}.dump(),
        [weak = weak_from_this(), weak_page = std::weak_ptr<Page>(page)](
            bool ok, const std::string& result) {
            // 网络错误会有事件;这里只处理浏览器连地址都不认的情况。
            const auto self = weak.lock();
            const auto current = weak_page.lock();
            if (ok || !self || !current) return;
            self->update_page(current, [&result](AgentBrowserState& state) {
                state.loading = false;
                state.content_state = kAgentBrowserContentStateNavigationError;
                state.failure_kind = "unexpected";
                state.error = "navigation failed (" + result + ")";
            });
            self->apply_bounds(current);
        });
    return true;
}

bool AgentBrowserHost::Impl::go_to_entry(const PagePtr& page, int entry_id) {
    if (!page->webview || entry_id == 0) return false;
    page->webview->send_command("Page.navigateToHistoryEntry", json{{"entryId", entry_id}}.dump());
    return true;
}

bool AgentBrowserHost::Impl::toggle_element_selection(const std::string& page_id,
                                                      std::string* error) {
    const auto page = find_page(page_id);
    if (!page || !page->webview) {
        assign_error(error, "Agent Browser page is still starting");
        return false;
    }
    if (page->state.element_selection_active) {
        // 脚本自己取消,结果从下面那次等待的回应里回来。
        const auto expression = "(() => { const value = globalThis['" +
            std::string(kAgentBrowserElementPickerKey) +
            "']; if (value && typeof value.cancel === 'function') value.cancel(); return true; })()";
        page->webview->send_command("Runtime.evaluate", json{
            {"expression", expression}, {"returnByValue", true}, {"userGesture", true}}.dump());
        return true;
    }
    const auto generation = ++page->selection_generation;
    update_page(page, [](AgentBrowserState& state) { state.element_selection_active = true; });
    const json params{{"expression", agent_browser_element_picker_expression()},
                      {"awaitPromise", true}, {"returnByValue", true}, {"userGesture", true}};
    page->webview->send_command("Runtime.evaluate", params.dump(),
        [weak = weak_from_this(), weak_page = std::weak_ptr<Page>(page), generation](
            bool ok, const std::string& result) {
            const auto self = weak.lock();
            const auto current = weak_page.lock();
            if (!self || !current || current->closing ||
                current->selection_generation != generation) {
                return;
            }
            const auto selected =
                ok ? agent_browser_selected_element(parse_object(result)) : json();
            current->state.element_selection_active = false;
            if (selected.is_object()) ++current->state.element_selection_serial;
            auto snapshot = current->state;
            if (selected.is_object()) snapshot.selected_element_json = selected.dump();
            self->emit_state(snapshot);
        });
    return true;
}

void AgentBrowserHost::Impl::evaluate_annotation(const PagePtr& page, std::uint64_t sequence,
                                                 std::string expression,
                                                 EvaluationResult completion,
                                                 browser_capture::Current active) {
    const auto is_current = [weak = weak_from_this(), weak_page = std::weak_ptr<Page>(page),
                             generation = page->generation, sequence, active] {
        const auto current = weak_page.lock();
        return !weak.expired() && current && !current->closing && current->webview &&
               current->generation == generation && current->annotations.sequence() == sequence &&
               (!active || active());
    };
    if (!page->webview) {
        completion(false, nullptr);
        return;
    }
    const std::weak_ptr<LinuxChromiumView> weak_view = page->webview;
    const json world{{"frameId", page->webview->target_id()}, {"worldName", kAnnotationWorld},
                     {"grantUniveralAccess", false}};
    page->webview->send_command("Page.createIsolatedWorld", world.dump(),
        [is_current, weak_view, expression = std::move(expression), completion](
            bool ok, const std::string& created) {
            const auto context = parse_object(created).value("executionContextId", 0);
            const auto view = weak_view.lock();
            if (!ok || context == 0 || !view || !is_current()) {
                completion(false, nullptr);
                return;
            }
            const json params{{"expression", expression}, {"contextId", context},
                              {"returnByValue", true}, {"awaitPromise", true}};
            view->send_command("Runtime.evaluate", params.dump(),
                [is_current, completion](bool evaluated, const std::string& raw) {
                    const auto response = parse_object(raw);
                    if (!evaluated || !is_current() || response.contains("exceptionDetails") ||
                        !response.contains("result")) {
                        completion(false, nullptr);
                        return;
                    }
                    completion(true, response["result"].value("value", json()));
                });
        });
}

} // namespace acecode::desktop

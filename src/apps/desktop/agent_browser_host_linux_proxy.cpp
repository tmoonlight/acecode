#include "agent_browser_host_linux.hpp"

#include "agent_browser_capture_cdp.hpp"
#include "agent_browser_host_common.hpp"
#include "ipc/agent_browser_runtime.hpp"
#include "page_annotation_host_submission.hpp"

#include "utils/token.hpp"
#include "utils/utf8_path.hpp"

#include <utility>

namespace acecode::desktop {
using namespace agent_browser_common;
using nlohmann::json;

bool AgentBrowserHost::Impl::publish_proxy() {
    const auto auth_token = generate_auth_token();
    const auto socket_path = path_to_utf8(agent_browser_proxy_socket_path(acecode_dir));
    // 在代理线程上运行:把请求派到主线程,等结果。这里不能持有 shared_ptr,否则最后一个引用
    // 可能在代理线程上放掉;析构函数先停代理线程,借用 stopping 是安全的。
    const auto error = proxy.start(socket_path,
        [weak = weak_from_this(), auth_token, dispatch = dispatch_handler,
         &stopping = proxy.stopping()](const json& request) -> json {
            const auto invalid = browser_proxy_request_error(request, auth_token,
                                                             "Agent Browser CDP method is invalid");
            if (!invalid.empty()) return {{"ok", false}, {"error", invalid}};
            const auto deadline = browser_proxy_deadline(request);
            const auto pending = std::make_shared<PendingProxyCall>();
            dispatch([weak, request, pending] {
                if (const auto self = weak.lock()) {
                    self->execute_proxy_request(request, pending);
                } else {
                    finish_proxy_call(pending, {{"ok", false}, {"error", "Agent Browser stopped"}});
                }
            });
            return pending->wait(request, stopping, deadline, "Agent Browser CDP call timed out");
        });
    if (!error.empty()) {
        fail(error);
        return false;
    }
    AgentBrowserRuntimeManifest manifest;
    manifest.desktop_pid = desktop_pid;
    manifest.desktop_instance_id = desktop_instance_id;
    manifest.user_data_dir = webview->user_data_path();
    manifest.pipe_name = socket_path;
    manifest.auth_token = auth_token;
    manifest.ready_at_ms = now_unix_ms();
    if (!write_agent_browser_runtime_manifest(manifest, acecode_dir)) {
        proxy.stop();
        fail("failed to publish Agent Browser runtime endpoint");
        return false;
    }
    return true;
}

std::string AgentBrowserHost::Impl::resolve_agent_page_id(const std::string& requested_page,
                                                          const AgentBrowserPageOwner& owner,
                                                          bool allow_create) {
    const auto resolution = directory.resolve_agent_page(requested_page, owner);
    if (!resolution.create) return resolution.page_id;
    return allow_create ? create_page(true, owner, true, false) : std::string();
}

void AgentBrowserHost::Impl::set_agent_target(const AgentBrowserPageOwner& owner,
                                              const std::string& page_id) {
    if (owner.empty() || !directory.set_agent_target(owner, page_id)) return;
    emit_changed(sync_agent_target_flags());
}

void AgentBrowserHost::Impl::execute_proxy_request(
    const json& request, const std::shared_ptr<PendingProxyCall>& pending) {
    const std::string operation = request.value("operation", "cdp");
    const std::string requested_page = request.value("page_id", "");
    const auto owner = parse_agent_browser_page_owner(
        request.contains("owner") ? request["owner"] : json());
    const auto succeed = [&pending](const std::string& page_id, json result) {
        finish_proxy_call(pending, {{"ok", true}, {"page_id", page_id}, {"result", std::move(result)}});
    };
    const auto reject = [&pending](const std::string& page_id, const std::string& error) {
        finish_proxy_call(pending, {{"ok", false}, {"page_id", page_id}, {"error", error}});
    };
    if (operation == "drain_store_tasks") {
        process_store_tasks();
        finish_proxy_call(pending, {{"ok", true}, {"result", json::object()}});
        return;
    }
    if (operation == "create_page") {
        const auto page_id = create_page(true, owner, true, browser_proxy_background_page(request));
        succeed(page_id, {{"page_id", page_id}});
        return;
    }
    // 关页和选页不替调用方新建;选页必须指明是哪一页。
    const auto page_id = operation == "select_page"
        ? requested_page
        : resolve_agent_page_id(requested_page, owner, operation != "close_page");
    const auto page = page_id.empty() ? nullptr : find_page(page_id);
    if (!page) {
        reject(page_id, "Agent Browser page was not found");
        return;
    }
    if (!page->state.shared_with_agent) {
        reject(page_id, "page_not_shared_with_agent");
        return;
    }
    if (operation == "claim_page") {
        set_agent_target(owner, page_id);
        succeed(page_id, {{"page_id", page_id}});
    } else if (operation == "close_page") {
        close_page(page_id, nullptr, nullptr);
        succeed(page_id, {{"closed", true}, {"page_id", page_id}});
    } else if (operation == "select_page") {
        // 有归属的选页只钉该会话的默认目标,不改变用户正在看的页。
        if (owner.empty()) {
            select_page(page_id, nullptr);
        } else {
            set_agent_target(owner, page_id);
        }
        succeed(page_id, {{"page_id", page_id}});
    } else {
        const auto params = request.value("params", json::object());
        run_agent_command(page, request.value("method", ""),
                          params.is_object() ? params : json::object(), pending);
    }
}

void AgentBrowserHost::Impl::run_agent_command(const PagePtr& page, const std::string& method,
                                               const json& params,
                                               const std::shared_ptr<PendingProxyCall>& pending) {
    if (!page->webview) {
        if (!page->state.error.empty()) {
            finish_proxy_call(pending, {{"ok", false}, {"page_id", page->id},
                                        {"error", page->state.error}});
        } else {
            page->queued.push_back({method, params, pending});
        }
        return;
    }
    keep_drawing(page);
    if (method == "Page.captureScreenshot") {
        capture_screenshot(page, params, pending);
        return;
    }
    ++page->agent_calls;
    page->webview->send_command(method, params.dump(),
        [weak_page = std::weak_ptr<Page>(page), page_id = page->id, pending](
            bool ok, const std::string& result) {
            if (const auto current = weak_page.lock()) --current->agent_calls;
            auto value = json::parse(ok ? result : "{}", nullptr, false);
            if (!ok || value.is_discarded()) {
                finish_proxy_call(pending, {{"ok", false}, {"page_id", page_id},
                    {"error", "Chromium CDP call failed (" + (ok ? "malformed JSON" : result) + ")"}});
                return;
            }
            finish_proxy_call(pending,
                              {{"ok", true}, {"page_id", page_id}, {"result", std::move(value)}});
        });
}

void AgentBrowserHost::Impl::capture_screenshot(const PagePtr& page, const json& params,
                                                const std::shared_ptr<PendingProxyCall>& pending,
                                                const std::string& annotation_validation) {
    bool full_page = false;
    const auto mode_error = browser_capture::request_mode(params, full_page);
    if (!mode_error.empty()) {
        finish_proxy_call(pending, {{"ok", false}, {"page_id", page->id}, {"error", mode_error},
                                    {"recoverable", true}});
        return;
    }
    const auto run = [weak_page = std::weak_ptr<Page>(page)](
                         const std::string& method, const json& arguments,
                         browser_capture::CommandResult done) {
        const auto current = weak_page.lock();
        if (!current || !current->webview) {
            done({}, "capture_page_closed");
            return;
        }
        ++current->agent_calls;
        current->webview->send_command(method, arguments.dump(),
            [weak_page, done](bool ok, const std::string& result) {
                if (const auto captured = weak_page.lock()) --captured->agent_calls;
                if (!ok) {
                    done({}, "capture_native_failed: " + result);
                    return;
                }
                auto value = json::parse(result, nullptr, false);
                const bool valid = value.is_object();
                done(valid ? std::move(value) : json(), valid ? "" : "capture_native_failed");
            });
    };
    // 视口截图不走整页那一套:批注按视口坐标裁剪,换成整页图会错位。
    if (!full_page) {
        run("Page.captureScreenshot", params, [pending, page_id = page->id](json value, std::string error) {
            finish_proxy_call(pending, error.empty()
                ? json{{"ok", true}, {"page_id", page_id}, {"result", std::move(value)}}
                : json{{"ok", false}, {"page_id", page_id}, {"error", error}});
        });
        return;
    }
    const bool trusted_annotation = !annotation_validation.empty();
    const auto current = [weak = weak_from_this(), weak_page = std::weak_ptr<Page>(page),
                          generation = page->generation, loader = page->load.loader_id(),
                          document = page->annotations.document_id(), trusted_annotation, pending] {
        const auto captured = weak_page.lock();
        return !weak.expired() && captured && !captured->closing && !pending->completed() &&
               captured->generation == generation && captured->load.loader_id() == loader &&
               captured->state.content_state == kAgentBrowserContentStateLive &&
               (trusted_annotation ? captured->annotations.document_id() == document
                                   : captured->state.shared_with_agent);
    };
    browser_capture::capture_cdp(page->id, params, run, current,
        [pending](json response) { finish_proxy_call(pending, std::move(response)); },
        annotation_capture_validation(annotation_validation,
            [weak = weak_from_this(), weak_page = std::weak_ptr<Page>(page), current](
                const std::string& expression, EvaluationResult done) {
                const auto self = weak.lock();
                const auto captured = weak_page.lock();
                if (!self || !captured || !current()) {
                    done(false, {});
                    return;
                }
                self->evaluate_annotation(captured, captured->annotations.sequence(), expression,
                                          std::move(done), current);
            }),
        page->annotations.requests.cleanup(pending));
}

} // namespace acecode::desktop

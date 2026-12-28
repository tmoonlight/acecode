#include "agent_browser_page_load.hpp"

#include "agent_browser_host.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

#include <nlohmann/json.hpp>

namespace acecode::desktop {
namespace {

std::string text(const nlohmann::json& object, const char* key) {
    const auto found = object.find(key);
    return found != object.end() && found->is_string() ? found->get<std::string>() : std::string();
}

nlohmann::json child(const nlohmann::json& object, const char* key) {
    const auto found = object.find(key);
    return found != object.end() && found->is_object() ? *found : nlohmann::json::object();
}

bool starts_with(const std::string& value, const char* prefix) {
    return value.rfind(prefix, 0) == 0;
}

} // namespace

std::string agent_browser_net_error_kind(const std::string& net_error) {
    struct Rule {
        const char* prefix;
        const char* kind;
    };
    // 按前缀匹配,先具体后笼统。
    static constexpr Rule kRules[] = {
        {"ERR_CERT_", "certificate"},
        {"ERR_SSL_", "secure_connection_failed"},
        {"ERR_NAME_", "name_not_resolved"},
        {"ERR_DNS_", "name_not_resolved"},
        {"ERR_CONNECTION_TIMED_OUT", "timeout"},
        {"ERR_TIMED_OUT", "timeout"},
        {"ERR_CONNECTION_RESET", "connection_reset"},
        {"ERR_CONNECTION_CLOSED", "connection_aborted"},
        {"ERR_CONNECTION_ABORTED", "connection_aborted"},
        {"ERR_CONNECTION_", "cannot_connect"},
        {"ERR_ADDRESS_", "server_unreachable"},
        {"ERR_INTERNET_DISCONNECTED", "disconnected"},
        {"ERR_NETWORK_CHANGED", "disconnected"},
        {"ERR_EMPTY_RESPONSE", "invalid_response"},
        {"ERR_INVALID_", "invalid_response"},
        {"ERR_RESPONSE_", "invalid_response"},
        {"ERR_HTTP2_", "invalid_response"},
        {"ERR_QUIC_", "invalid_response"},
        {"ERR_TOO_MANY_REDIRECTS", "redirect_failed"},
        {"ERR_UNSAFE_REDIRECT", "redirect_failed"},
        {"ERR_PROXY_AUTH", "proxy_authentication_required"},
        {"ERR_TUNNEL_CONNECTION_FAILED", "cannot_connect"},
        {"ERR_PROXY_", "cannot_connect"},
    };
    const std::string name = starts_with(net_error, "net::") ? net_error.substr(5) : net_error;
    const auto found = std::find_if(std::begin(kRules), std::end(kRules),
                                    [&name](const Rule& rule) { return starts_with(name, rule.prefix); });
    return found == std::end(kRules) ? "unexpected" : found->kind;
}

AgentBrowserPageLoad::AgentBrowserPageLoad(std::string main_frame_id)
    : main_frame_id_(std::move(main_frame_id)) {
    state_.content_state = kAgentBrowserContentStateEmpty;
}

AgentBrowserLoadUpdate AgentBrowserPageLoad::on_event(const std::string& method,
                                                      const nlohmann::json& params) {
    if (!params.is_object()) return {};
    if (method == "Network.requestWillBeSent") return on_request(params);
    if (method == "Network.loadingFailed") return on_request_failed(params);
    if (method == "Page.frameNavigated") return on_committed(params);
    if (method == "Page.domContentEventFired" || method == "Page.loadEventFired") {
        return show_if_ready();
    }
    if (method == "Page.frameStoppedLoading") {
        if (text(params, "frameId") != main_frame_id_) return {};
        auto update = show_if_ready();
        update.changed = update.changed || state_.loading;
        state_.loading = false;
        return update;
    }
    if (method == "Page.navigatedWithinDocument") {
        if (text(params, "frameId") != main_frame_id_) return {};
        state_.url = text(params, "url");
        AgentBrowserLoadUpdate update;
        update.changed = update.same_document = true;
        return update;
    }
    if (method == "Inspector.targetCrashed" || method == "Target.targetCrashed") {
        return on_crashed(params);
    }
    return {};
}

AgentBrowserLoadUpdate AgentBrowserPageLoad::on_request(const nlohmann::json& params) {
    const auto request_id = text(params, "requestId");
    if (text(params, "type") != "Document" || text(params, "frameId") != main_frame_id_ ||
        request_id.empty() || request_id != text(params, "loaderId")) {
        return {};
    }
    const auto request = child(params, "request");
    AgentBrowserLoadUpdate update;
    update.changed = true;
    if (request_id != loader_id_) {
        update.started = true;
        if (state_.content_state != kAgentBrowserContentStateLoading) before_ = state_;
        loader_id_ = request_id;
        committed_ = false;
        state_ = {};
        state_.content_state = kAgentBrowserContentStateLoading;
        state_.loading = true;
    }
    // 重定向沿用同一个请求编号,只换地址。
    state_.url = text(request, "url") + text(request, "urlFragment");
    return update;
}

AgentBrowserLoadUpdate AgentBrowserPageLoad::on_request_failed(const nlohmann::json& params) {
    if (loader_id_.empty() || text(params, "requestId") != loader_id_ || committed_) return {};
    const auto net_error = text(params, "errorText");
    AgentBrowserLoadUpdate update;
    update.changed = true;
    if (net_error == "net::ERR_ABORTED") {
        // 变成下载、204、或者被用户停掉:网页没动。取消的通知可能来两次。
        if (state_.content_state != kAgentBrowserContentStateLoading) return {};
        state_ = before_;
        state_.loading = false;
        return update;
    }
    fail(net_error);
    return update;
}

AgentBrowserLoadUpdate AgentBrowserPageLoad::on_committed(const nlohmann::json& params) {
    const auto frame = child(params, "frame");
    if (frame.contains("parentId") || text(frame, "id") != main_frame_id_) return {};
    AgentBrowserLoadUpdate update;
    update.changed = update.new_document = true;
    const auto url = text(frame, "url") + text(frame, "urlFragment");
    const auto unreachable = text(frame, "unreachableUrl");
    if (!unreachable.empty() || starts_with(url, "chrome-error:")) {
        // 浏览器自己的错误页。失败原因可能已经收到,也可能随后才来。
        if (!unreachable.empty()) state_.url = unreachable;
        if (state_.content_state != kAgentBrowserContentStateNavigationError) fail({});
        return update;
    }
    loader_id_ = text(frame, "loaderId");
    committed_ = true;
    const bool was_loading = state_.loading;
    state_ = {};
    state_.url = url;
    state_.loading = was_loading;
    if (url == "about:blank") {
        state_.content_state = kAgentBrowserContentStateEmpty;
        state_.loading = false;
        return update;
    }
    state_.content_state = kAgentBrowserContentStateLoading;
    if (text(params, "type") == "BackForwardCacheRestore") {
        // 整页从缓存恢复,不会再有加载完成的事件。
        update.shown = show_if_ready().shown;
        state_.loading = false;
    }
    return update;
}

AgentBrowserLoadUpdate AgentBrowserPageLoad::on_crashed(const nlohmann::json& params) {
    const auto status = text(params, "status");
    AgentBrowserLoadUpdate update;
    update.changed = update.new_document = true;
    committed_ = false;
    loader_id_.clear();
    state_.loading = false;
    state_.content_state = kAgentBrowserContentStateProcessFailed;
    // 同一次退出有两条事件,只有一条带原因。
    if (status == "oom") {
        state_.failure_kind = "out_of_memory";
    } else if (state_.failure_kind != "out_of_memory") {
        state_.failure_kind = "render_process_exited";
    }
    state_.error = "render process exited" + (status.empty() ? std::string() : " (" + status + ")");
    return update;
}

AgentBrowserLoadUpdate AgentBrowserPageLoad::show_if_ready() {
    if (!committed_ || state_.content_state != kAgentBrowserContentStateLoading) return {};
    state_.content_state = kAgentBrowserContentStateLive;
    AgentBrowserLoadUpdate update;
    update.changed = update.shown = true;
    return update;
}

void AgentBrowserPageLoad::fail(const std::string& net_error) {
    state_.loading = false;
    state_.content_state = kAgentBrowserContentStateNavigationError;
    state_.failure_kind = agent_browser_net_error_kind(net_error);
    state_.error = "navigation failed" + (net_error.empty() ? std::string() : " (" + net_error + ")");
}

} // namespace acecode::desktop

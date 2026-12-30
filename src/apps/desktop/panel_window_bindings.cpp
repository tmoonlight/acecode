#include "panel_window_bindings.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <exception>
#include <memory>
#include <utility>

namespace acecode::desktop {

namespace {

constexpr std::string_view kAllowedBindingPrefix = "aceDesktop_agentBrowser";
constexpr std::size_t kMaxBindingNameLength = 96;
constexpr std::size_t kMaxCallIdLength = 64;

bool is_word_char(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
           ch == '_';
}

bool is_valid_call_id(std::string_view id) {
    if (id.empty() || id.size() > kMaxCallIdLength) return false;
    for (const char ch : id) {
        if (!is_word_char(ch) && ch != '-') return false;
    }
    return true;
}

std::string failure_json(std::string_view error) {
    return nlohmann::json{{"ok", false}, {"error", std::string(error)}}.dump();
}

} // namespace

bool panel_window_bridge_allows(std::string_view binding_name) {
    if (binding_name.size() <= kAllowedBindingPrefix.size() ||
        binding_name.size() > kMaxBindingNameLength ||
        binding_name.substr(0, kAllowedBindingPrefix.size()) != kAllowedBindingPrefix) {
        return false;
    }
    for (const char ch : binding_name) {
        if (!is_word_char(ch)) return false;
    }
    return true;
}

std::optional<PanelBridgeCall> parse_panel_bridge_call(std::string_view message) {
    if (message.empty() || message.front() != '{') return std::nullopt;
    const auto value = nlohmann::json::parse(message, nullptr, false);
    if (!value.is_object()) return std::nullopt;
    const auto type = value.find("type");
    const auto id = value.find("id");
    const auto name = value.find("name");
    const auto args = value.find("args");
    if (type == value.end() || !type->is_string() || *type != kPanelBridgeCallType ||
        id == value.end() || !id->is_string() || name == value.end() || !name->is_string() ||
        args == value.end() || !args->is_array()) {
        return std::nullopt;
    }
    PanelBridgeCall call;
    call.id = id->get<std::string>();
    call.name = name->get<std::string>();
    if (!is_valid_call_id(call.id) || !panel_window_bridge_allows(call.name)) return std::nullopt;
    call.args_json = args->dump();
    return call;
}

std::string panel_bridge_reply(std::string_view id, std::string_view result_json) {
    auto result = nlohmann::json::parse(result_json, nullptr, false);
    if (result.is_discarded()) result = nlohmann::json::parse(failure_json("invalid binding reply"));
    return nlohmann::json{
        {"type", kPanelBridgeReplyType},
        {"id", std::string(id)},
        {"result", std::move(result)},
    }.dump();
}

std::string panel_agent_browser_init_script(std::string_view os) {
    if (os != "windows" && os != "macos" && os != "linux") return {};
    return "window.__ACECODE_PANEL_AGENT_BROWSER__ = true;\nwindow.__ACECODE_OS__ = \"" +
           std::string(os) + "\";";
}

bool PanelBindingRegistry::add(const std::string& name, Handler handler) {
    if (!handler || !panel_window_bridge_allows(name)) return false;
    handlers_[name] = std::move(handler);
    return true;
}

bool PanelBindingRegistry::contains(const std::string& name) const {
    return handlers_.find(name) != handlers_.end();
}

void PanelBindingRegistry::call(void* window,
                                const std::string& name,
                                const std::string& args_json,
                                Reply reply) {
    auto sent = std::make_shared<std::atomic<bool>>(false);
    Reply deliver = [sent, reply = std::move(reply)](const std::string& result) {
        if (!sent->exchange(true) && reply) reply(result);
    };
    const auto found = handlers_.find(name);
    if (found == handlers_.end()) {
        deliver(failure_json("binding is unavailable in the panel window"));
        return;
    }
    // 拷一份:binding 运行中重新登记同名 binding 也不会把正在跑的这份析构掉。
    const Handler handler = found->second;
    void* const previous = caller_;
    caller_ = window;
    try {
        handler(args_json, deliver);
    } catch (const std::exception& error) {
        deliver(failure_json(error.what()));
    } catch (...) {
        deliver(failure_json("binding failed"));
    }
    caller_ = previous;
}

} // namespace acecode::desktop

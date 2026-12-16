// routes_plugin_actions.cpp — 插件设置页的按钮(openspec add-plugin-settings-actions)。
//
// POST /api/plugins/<名字>/actions/<动作 id>        运行一个动作
// POST /api/plugins/<名字>/actions/<动作 id>/stop   结束 command 动作的运行
// GET  /api/plugins/<名字>/pages/<动作 id>          page 动作的页面源码(纯文本,前端放进隔离框)
//
// 只给本机直连(动作会在这台机器上运行插件程序、打开浏览器),照常鉴权。插件必须在全局层启用。
// command 动作第一次运行前要用户确认:没确认过或定义变了回 409 ACTION_NEEDS_TRUST 和实际命令行,
// 页面确认后带 trust: true 重发。运行过程中的事件经本机 WebSocket 推 plugin_action。
#include "web/server_impl.hpp"
#include "web/auth.hpp"

#include "channels/core/host.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_options.hpp"
#include "plugins/plugin_store.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/uuid.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace acecode::web {
using nlohmann::json;
namespace {

crow::response actions_reply(int status, const json& body) {
    crow::response response(status, body.dump(-1, ' ', false, json::error_handler_t::replace));
    response.add_header("Content-Type", "application/json");
    response.add_header("Cache-Control", "no-store");
    return response;
}

crow::response actions_error(int status, const std::string& code, const std::string& message) {
    return actions_reply(status, {{"error", code}, {"message", ensure_utf8(message)}});
}

bool valid_run_id(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

const plugins::SettingsActionSpec* find_action(const plugins::LoadedPlugin& plugin, const std::string& id) {
    const auto& actions = plugin.manifest.settings_actions;
    const auto found = std::find_if(actions.begin(), actions.end(),
                                    [&id](const plugins::SettingsActionSpec& action) { return action.id == id; });
    return found == actions.end() ? nullptr : &*found;
}

bool http_url(const std::string& url) {
    return url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0;
}

constexpr std::uintmax_t kMaxPluginPageBytes = 1024 * 1024;

} // namespace

// 选项写进去之后:核对线程发现变化时会刷新运行时并广播,这里只是不等下一秒。
void WebServer::Impl::after_plugin_options_written() {
    if (plugin_options_watch) plugin_options_watch->check_now();
}

void WebServer::Impl::register_plugin_actions() {
    const std::string data_dir = get_acecode_dir();
    {
        PluginActionHooks hooks;
        hooks.publish = [ref = ws_listener_lifetime.ref(*this)](const json& payload) {
            ref.with([&payload](Impl& self) { self.broadcast_local_event("plugin_action", payload); });
        };
        hooks.options_written = [ref = ws_listener_lifetime.ref(*this)](const std::string&) {
            ref.with([](Impl& self) { self.after_plugin_options_written(); });
        };
        plugin_actions = std::make_unique<PluginActionRunner>(data_dir, std::move(hooks));
        plugin_options_watch = std::make_unique<PluginOptionsWatch>(
            data_dir,
            [ref = ws_listener_lifetime.ref(*this)](const json& payload) {
                ref.with([&payload](Impl& self) { self.broadcast_local_event("plugin_options_changed", payload); });
            },
            [ref = ws_listener_lifetime.ref(*this)]() {
                ref.with([](Impl& self) { self.refresh_plugin_runtime_now(); });
            });
    }

    // 本机直连 + 鉴权;不满足时返回要回给客户端的响应。
    const auto gate = [this](const crow::request& req) -> std::optional<crow::response> {
        if (!is_trusted_local_client_address(req.remote_ip_address)) {
            log_unauthorized(req.url, req.remote_ip_address, "plugin actions non-local");
            return with_cors(req, actions_error(403, "LOCAL_ONLY", "plugin actions only run on this computer"));
        }
        if (auto rejected = require_auth(req)) return rejected;
        return std::nullopt;
    };

    CROW_ROUTE(app, "/api/plugins/<string>/actions/<string>").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&, const std::string&) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/plugins/<string>/actions/<string>/stop").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&, const std::string&) { return cors_preflight(req); });

    // page 动作的页面:按「插件名 + 动作 id」取,不接受路径。和特效页一样以纯文本返回(nosniff),
    // 浏览器直接打开这个地址也不会在 daemon 源下执行脚本;前端放进只允许脚本、禁一切网络的隔离框。
    CROW_ROUTE(app, "/api/plugins/<string>/pages/<string>").methods(crow::HTTPMethod::GET)
    ([this, gate](const crow::request& req, const std::string& name, const std::string& id) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        const auto catalog = plugins::process_plugin_catalog();
        const auto* plugin = catalog ? catalog->find(name) : nullptr;
        if (!plugin) return with_cors(req, actions_error(409, "PLUGIN_NOT_ENABLED", "plugin is not enabled"));
        const auto* action = find_action(*plugin, id);
        if (!action || action->kind != "page") {
            return with_cors(req, actions_error(404, "PAGE_NOT_FOUND", "page not found"));
        }
        const auto path = plugins::resolve_contained_path(plugin->root, action->page);
        std::error_code ec;
        const auto size = path ? std::filesystem::file_size(*path, ec) : 0;
        if (!path || ec || size > kMaxPluginPageBytes) {
            return with_cors(req, actions_error(413, "PAGE_TOO_LARGE", "page is missing or larger than 1 MiB"));
        }
        std::ifstream in(*path, std::ios::binary);
        std::ostringstream buffer;
        buffer << in.rdbuf();
        crow::response response(200, buffer.str());
        response.add_header("Content-Type", "text/plain; charset=utf-8");
        response.add_header("X-Content-Type-Options", "nosniff");
        response.add_header("Cache-Control", "no-store");
        return with_cors(req, std::move(response));
    });

    CROW_ROUTE(app, "/api/plugins/<string>/actions/<string>").methods(crow::HTTPMethod::POST)
    ([this, gate, data_dir](const crow::request& req, const std::string& name, const std::string& id) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        json body = json::parse(req.body.empty() ? std::string("{}") : req.body, nullptr, false);
        if (body.is_discarded() || !body.is_object()) {
            return with_cors(req, actions_error(400, "BAD_JSON", "invalid JSON"));
        }
        const json args = body.contains("args") && body["args"].is_object() ? body["args"] : json::object();
        const auto catalog = plugins::process_plugin_catalog();
        const auto* plugin = catalog ? catalog->find(name) : nullptr;
        if (!plugin) return with_cors(req, actions_error(409, "PLUGIN_NOT_ENABLED", "plugin is not enabled"));
        const auto* action = find_action(*plugin, id);
        if (!action) return with_cors(req, actions_error(404, "ACTION_NOT_FOUND", "action not found"));

        if (action->kind == "url") {
            return with_cors(req, actions_reply(200, {{"kind", "url"}, {"ok", true}, {"openUrl", action->url}}));
        }
        if (action->kind == "connector") {
            if (!deps.channel_host || plugin->components.channels.empty()) {
                return with_cors(req, actions_error(409, "CONNECTOR_NOT_RUNNING", "the plugin has no messaging channel"));
            }
            const std::string platform = plugin->components.channels.front().name;
            json result;
            try {
                result = deps.channel_host->platform(platform).action(action->action, args);
            } catch (const std::exception& e) {
                return with_cors(req, actions_error(409, "CONNECTOR_NOT_RUNNING", e.what()));
            }
            json reply = {{"kind", "connector"}, {"ok", true}};
            if (result.is_object()) {
                reply["ok"] = result.value("ok", true) == true;
                if (result.contains("message") && result["message"].is_string()) reply["message"] = result["message"];
                if (result.contains("open_url") && result["open_url"].is_string() &&
                    http_url(result["open_url"].get<std::string>())) {
                    reply["openUrl"] = result["open_url"];
                }
                if (result.contains("options") && result["options"].is_object()) {
                    const auto written = plugins::write_plugin_options(data_dir, name, result["options"]);
                    if (!written.ok) {
                        LOG_WARN("[plugins] connector returned options that were rejected: " + written.error);
                    } else if (!written.changed.empty()) {
                        after_plugin_options_written();
                    }
                }
                if (result.contains("data")) reply["data"] = result["data"];
            }
            return with_cors(req, actions_reply(200, reply));
        }
        if (action->kind == "command") {
            const std::string fingerprint = plugins::settings_action_fingerprint(*action);
            const auto& trusted = plugin->record.trusted_actions;
            const bool known = trusted.is_object() && trusted.contains(id) && trusted[id] == fingerprint;
            if (!known) {
                if (body.value("trust", false) != true) {
                    return with_cors(req, actions_reply(409, {
                        {"error", "ACTION_NEEDS_TRUST"},
                        {"message", "confirm the program before it runs"},
                        {"command", plugins::settings_action_command_line(*action)},
                    }));
                }
                std::string error;
                const bool saved = plugins::update_installed_plugin(
                    data_dir, name,
                    [&id, &fingerprint](plugins::InstalledPlugin& record) {
                        if (!record.trusted_actions.is_object()) record.trusted_actions = json::object();
                        record.trusted_actions[id] = fingerprint;
                        return true;
                    },
                    &error);
                if (!saved) return with_cors(req, actions_error(500, "PLUGIN_SAVE_FAILED", error));
                plugins::invalidate_process_plugin_catalog();
                LOG_INFO("[plugins] user confirmed action " + name + "/" + id);
            }
            std::string run_id = body.value("runId", std::string{});
            if (!valid_run_id(run_id)) run_id = generate_uuid();
            std::string error;
            if (!plugin_actions || !plugin_actions->start(*plugin, *action, run_id, args, &error)) {
                return with_cors(req, actions_error(409, "ACTION_START_FAILED", error));
            }
            return with_cors(req, actions_reply(202, {{"kind", "command"}, {"runId", run_id}, {"started", true}}));
        }
        return with_cors(req, actions_reply(200, {{"kind", action->kind}, {"ok", true}}));
    });

    CROW_ROUTE(app, "/api/plugins/<string>/actions/<string>/stop").methods(crow::HTTPMethod::POST)
    ([this, gate](const crow::request& req, const std::string& name, const std::string& id) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        const bool stopped = plugin_actions && plugin_actions->stop(name, id);
        return with_cors(req, actions_reply(200, {{"stopped", stopped}}));
    });
}

} // namespace acecode::web

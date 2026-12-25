// routes_plugins.cpp — 插件的列表、详情、启停、选项、安装、卸载、Claude Code 导入与特效页面。
#include "web/server_impl.hpp"
#include "web/plugin_runtime_refresh.hpp"

#include "hooks/hook_manager.hpp"
#include "hooks/hook_registry.hpp"
#include "plugin_install/claude_import.hpp"
#include "plugin_install/official_plugins.hpp"
#include "plugin_install/plugin_icon_image.hpp"
#include "plugin_install/plugin_install.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_options.hpp"
#include "plugins/plugin_report.hpp"
#include "plugins/plugin_settings.hpp"
#include "plugins/plugin_store.hpp"
#include "session_host/session_registry.hpp"
#include "tool/mcp_manager.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace acecode::web {
using nlohmann::json;
namespace {

constexpr std::uintmax_t kMaxEffectPageBytes = 1024 * 1024;

crow::response plugins_reply(int status, const json& body) {
    crow::response response(status, body.dump(-1, ' ', false, json::error_handler_t::replace));
    response.add_header("Content-Type", "application/json");
    response.add_header("Cache-Control", "no-store");
    return response;
}

crow::response plugins_error(int status, const std::string& code, const std::string& message) {
    return plugins_reply(status, {{"error", code}, {"message", ensure_utf8(message)}});
}

// version:请求地址里带的图标版本(目录图标是 key)。与图片对得上时同一个地址的内容不会再变,
// 浏览器可以一直用存下来的那份;对不上(刚更新过插件)就不存。
crow::response plugin_icon_reply(std::optional<plugins::PluginIconImage> image, const std::string& version) {
    if (!image) return plugins_error(404, "ICON_NOT_FOUND", "plugin has no icon");
    crow::response response(200, std::move(image->bytes));
    response.add_header("Content-Type", image->mime);
    response.add_header("X-Content-Type-Options", "nosniff");
    const bool matches = !version.empty() && version == image->version;
    response.add_header("Cache-Control", matches ? "private, max-age=31536000, immutable" : "private, no-store");
    return response;
}

std::optional<json> parse_body(const crow::request& req) {
    json body = json::parse(req.body.empty() ? std::string("{}") : req.body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) return std::nullopt;
    return body;
}

std::string data_dir() {
    return get_acecode_dir();
}

bool option_enabled(const plugins::LoadedPlugin& plugin, const std::string& option) {
    if (option.empty()) return true;
    return plugin.options.is_object() && plugin.options.contains(option) &&
           plugin.options[option].is_boolean() && plugin.options[option].get<bool>();
}

} // namespace

void WebServer::Impl::register_plugins() {
    // ?workspace=<hash>:由服务端解析成工作区目录,不接受客户端传来的路径。
    // 没带参数 = 全局层;带了但不认识 = nullopt(404)。
    const auto workspace_cwd = [this](const crow::request& req) -> std::optional<std::string> {
        const char* hash = req.url_params.get("workspace");
        if (!hash || !*hash) return std::string{};
        const auto workspace = resolve_workspace(hash);
        if (!workspace) return std::nullopt;
        return workspace->cwd;
    };
    // 特效按触发它的会话自己的目录分层(网页模式下会话不一定挂在注册过的工作区上);
    // 会话不在内存里时退回 ?workspace=。
    const auto effect_cwd = [this, workspace_cwd](const crow::request& req) -> std::optional<std::string> {
        const char* session = req.url_params.get("session");
        if (session && *session && deps.session_registry) {
            if (auto entry = deps.session_registry->acquire(session)) {
                return entry->no_workspace ? std::string{} : entry->cwd;
            }
        }
        return workspace_cwd(req);
    };

    const auto refresh_runtime = [this]() { refresh_plugin_runtime_now(); };

    CROW_ROUTE(app, "/api/plugins").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/plugins/<string>").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/plugins/install").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/plugins/inspect").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/plugins/claude/import").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/plugins/<string>/icon").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/plugins/catalog/<string>/icon").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/plugins/catalog/<string>/install").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/plugins/catalog/news").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/plugins/catalog/news/seen").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/plugins/<string>/trust-hooks").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req, const std::string&) { return cors_preflight(req); });

    // 安装类接口的返回:重新取一次带分层与 hooks.pending 的报告(运行时已刷新),取不到时用安装结果里的那份。
    const auto installed_report = [](const plugins::InstallOutcome& outcome) {
        auto report = plugins::installed_plugin_report(data_dir(), outcome.record.name);
        return report ? *report : outcome.report;
    };

    // 设置页按钮:还在运行的 command 动作(常驻的显示成「停止」)。
    const auto add_running_actions = [this](json& report) {
        if (!report.is_object()) return;
        report["runningActions"] = plugin_actions ? plugin_actions->running(report.value("name", std::string{}))
                                                  : std::vector<std::string>{};
    };

    CROW_ROUTE(app, "/api/plugins").methods(crow::HTTPMethod::GET)
    ([this, workspace_cwd, add_running_actions](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto cwd = workspace_cwd(req);
        if (!cwd) return with_cors(req, plugins_error(404, "UNKNOWN_WORKSPACE", "unknown workspace"));
        try {
            json reports = plugins::list_installed_plugin_reports(data_dir(), *cwd);
            for (auto& report : reports) add_running_actions(report);
            return with_cors(req, plugins_reply(200, {
                {"plugins", std::move(reports)},
                {"workspace", plugins::workspace_plugin_settings_report(data_dir(), *cwd)},
            }));
        } catch (const std::exception& e) {
            return with_cors(req, plugins_error(500, "PLUGINS_READ_FAILED", e.what()));
        }
    });

    // 当前该播放的特效:插件已启用、且控制它的选项是开着的。每次触发前现取,不缓存。
    CROW_ROUTE(app, "/api/plugins/effects").methods(crow::HTTPMethod::GET)
    ([this, effect_cwd](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto cwd = effect_cwd(req);
        if (!cwd) return with_cors(req, plugins_error(404, "UNKNOWN_WORKSPACE", "unknown workspace"));
        json effects = json::array();
        if (auto catalog = plugins::process_plugin_catalog(*cwd)) {
            for (const auto& plugin : catalog->plugins) {
                for (const auto& effect : plugin.components.effects) {
                    if (!option_enabled(plugin, effect.spec.option)) continue;
                    effects.push_back({
                        {"plugin", plugin.name},
                        {"name", effect.spec.name},
                        {"events", effect.spec.events},
                        {"durationMs", effect.spec.duration_ms},
                    });
                }
            }
        }
        return with_cors(req, plugins_reply(200, {{"effects", std::move(effects)}}));
    });

    // 特效页面按「插件名 + 特效名」取,不接受路径。以纯文本返回(nosniff),
    // 浏览器直接打开这个地址也不会在 daemon 源下执行脚本;前端放进隔离框播放。
    CROW_ROUTE(app, "/api/plugins/<string>/effects/<string>").methods(crow::HTTPMethod::GET)
    ([this, effect_cwd](const crow::request& req, const std::string& name, const std::string& effect_name) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto cwd = effect_cwd(req);
        if (!cwd) return with_cors(req, plugins_error(404, "UNKNOWN_WORKSPACE", "unknown workspace"));
        auto catalog = plugins::process_plugin_catalog(*cwd);
        const auto* plugin = catalog ? catalog->find(name) : nullptr;
        if (!plugin) return with_cors(req, plugins_error(404, "PLUGIN_NOT_FOUND", "plugin is not enabled"));
        for (const auto& effect : plugin->components.effects) {
            if (effect.spec.name != effect_name) continue;
            std::error_code ec;
            const auto size = std::filesystem::file_size(effect.page, ec);
            if (ec || size > kMaxEffectPageBytes) {
                return with_cors(req, plugins_error(413, "EFFECT_TOO_LARGE", "effect page is missing or larger than 1 MiB"));
            }
            std::ifstream in(effect.page, std::ios::binary);
            std::ostringstream buffer;
            buffer << in.rdbuf();
            crow::response response(200, buffer.str());
            response.add_header("Content-Type", "text/plain; charset=utf-8");
            response.add_header("X-Content-Type-Options", "nosniff");
            response.add_header("Cache-Control", "no-store");
            return with_cors(req, std::move(response));
        }
        return with_cors(req, plugins_error(404, "EFFECT_NOT_FOUND", "effect not found"));
    });

    // 插件自带的图标(位图)。?v= 是报告里的 icon 版本。
    CROW_ROUTE(app, "/api/plugins/<string>/icon").methods(crow::HTTPMethod::GET)
    ([this](const crow::request& req, const std::string& name) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const char* version = req.url_params.get("v");
        return with_cors(req, plugin_icon_reply(plugins::read_installed_plugin_icon(data_dir(), name),
                                                version ? version : ""));
    });

    CROW_ROUTE(app, "/api/plugins/inspect").methods(crow::HTTPMethod::POST)
    ([this](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        auto body = parse_body(req);
        if (!body || !(*body)["path"].is_string()) {
            return with_cors(req, plugins_error(400, "BAD_REQUEST", "path is required"));
        }
        const auto outcome = plugins::inspect_plugin_source(
            data_dir(), path_from_utf8((*body)["path"].get<std::string>()));
        if (!outcome.ok) {
            return with_cors(req, plugins_reply(422, {{"error", "PLUGIN_INVALID"},
                {"message", ensure_utf8(outcome.error)}, {"diagnostics", outcome.diagnostics}}));
        }
        return with_cors(req, plugins_reply(200, {{"plugin", outcome.report}, {"diagnostics", outcome.diagnostics}}));
    });

    CROW_ROUTE(app, "/api/plugins/install").methods(crow::HTTPMethod::POST)
    ([this, refresh_runtime, installed_report](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        auto body = parse_body(req);
        if (!body || !(*body)["path"].is_string()) {
            return with_cors(req, plugins_error(400, "BAD_REQUEST", "path is required"));
        }
        std::lock_guard<std::mutex> lock(plugins_mu);
        const std::string sha = body->value("sha256", std::string{});
        const auto outcome = plugins::install_plugin_from_path(
            data_dir(), path_from_utf8((*body)["path"].get<std::string>()), {}, sha);
        if (!outcome.ok) {
            return with_cors(req, plugins_error(422, "PLUGIN_INSTALL_FAILED", outcome.error));
        }
        refresh_runtime();
        int trusted = 0;
        if (body->value("trustHooks", false)) {
            std::string trust_error;
            trusted = plugins::trust_installed_plugin_hooks(outcome.record.name, &trust_error);
            if (trusted < 0) LOG_WARN("[plugins] cannot trust hooks: " + trust_error);
            refresh_runtime();
        }
        return with_cors(req, plugins_reply(200, {{"plugin", installed_report(outcome)},
            {"updated", outcome.updated}, {"trustedHooks", std::max(trusted, 0)}}));
    });

    // 把这个插件当前的钩子命令记为已信任:安装后的确认框与插件详情里的「信任钩子」。
    // 只信任此刻的定义原文;插件升级后命令变了,新命令回到待信任。
    CROW_ROUTE(app, "/api/plugins/<string>/trust-hooks").methods(crow::HTTPMethod::POST)
    ([this, refresh_runtime](const crow::request& req, const std::string& name) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        std::lock_guard<std::mutex> lock(plugins_mu);
        if (!plugins::find_installed_plugin(data_dir(), name)) {
            return with_cors(req, plugins_error(404, "PLUGIN_NOT_FOUND", "plugin is not installed"));
        }
        std::string error;
        const int trusted = plugins::trust_installed_plugin_hooks(name, &error);
        if (trusted < 0) return with_cors(req, plugins_error(500, "PLUGIN_SAVE_FAILED", error));
        refresh_runtime();
        auto report = plugins::installed_plugin_report(data_dir(), name);
        return with_cors(req, plugins_reply(200, {{"plugin", report ? *report : json::object()},
            {"trustedHooks", trusted}}));
    });

    CROW_ROUTE(app, "/api/plugins/claude").methods(crow::HTTPMethod::GET)
    ([this](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        json items = json::array();
        for (const auto& candidate : plugins::list_claude_plugins(data_dir())) {
            items.push_back(plugins::claude_candidate_to_json(candidate));
        }
        return with_cors(req, plugins_reply(200, {{"plugins", std::move(items)}}));
    });

    CROW_ROUTE(app, "/api/plugins/claude/import").methods(crow::HTTPMethod::POST)
    ([this, refresh_runtime, installed_report](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        auto body = parse_body(req);
        if (!body || !(*body)["ids"].is_array()) {
            return with_cors(req, plugins_error(400, "BAD_REQUEST", "ids is required"));
        }
        std::lock_guard<std::mutex> lock(plugins_mu);
        json results = json::array();
        std::vector<std::string> imported;
        for (const auto& id : (*body)["ids"]) {
            if (!id.is_string()) continue;
            auto outcome = plugins::import_claude_plugin(data_dir(), id.get<std::string>());
            json item = {{"id", id}, {"ok", outcome.ok}};
            if (outcome.ok) {
                item["plugin"] = installed_report(outcome);
                imported.push_back(outcome.record.name);
            } else {
                item["message"] = ensure_utf8(outcome.error);
            }
            results.push_back(std::move(item));
        }
        refresh_runtime();
        if (body->value("trustHooks", false)) {
            for (const auto& name : imported) plugins::trust_installed_plugin_hooks(name);
            refresh_runtime();
        }
        return with_cors(req, plugins_reply(200, {{"results", std::move(results)}}));
    });

    // 官方插件目录(主题工坊上架的插件)。拿不到目录时仍回 200,plugins 为空并带 error,
    // 页面照常显示已安装的插件。?refresh=1 跳过缓存。
    // 目录实例与「新插件」后台检测共用(official_plugins):页面打开时看到的新插件
    // 也并进新插件记录,不会过几个小时才冒出红点。
    const auto official = official_plugins;
    const auto update_base = [this]() {
        std::shared_lock<std::shared_mutex> lock(app_config_mu);
        return (deps.app_config ? deps.app_config->upgrade : UpgradeConfig{}).service_base_url();
    };
    {
        plugins::CatalogNewsWatchHooks hooks;
        hooks.update_base = [ref = ws_listener_lifetime.ref(*this)]() {
            std::string base;
            ref.with([&base](Impl& self) {
                std::shared_lock<std::shared_mutex> lock(self.app_config_mu);
                base = (self.deps.app_config ? self.deps.app_config->upgrade : UpgradeConfig{}).service_base_url();
            });
            return base;
        };
        hooks.publish = [ref = ws_listener_lifetime.ref(*this)](const std::vector<std::string>& unseen) {
            const json payload = {{"unseen", unseen}};
            ref.with([&payload](Impl& self) { self.broadcast_local_event("plugin_catalog_news", payload); });
        };
        plugin_news = std::make_unique<plugins::CatalogNewsWatcher>(data_dir(), official, std::move(hooks));
    }
    CROW_ROUTE(app, "/api/plugins/catalog").methods(crow::HTTPMethod::GET)
    ([this, official, update_base](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const char* refresh = req.url_params.get("refresh");
        const bool refreshed = refresh && std::string(refresh) == "1";
        const auto catalog = official->list(data_dir(), update_base(), refreshed);
        if (!catalog.ok) LOG_WARN("[plugins] official catalog unavailable: " + catalog.error);
        if (catalog.ok && plugins::record_catalog_news(data_dir(), catalog, std::nullopt) && plugin_news) {
            plugin_news->publish_if_changed();
        }
        json body = {{"plugins", catalog.plugins}};
        if (!catalog.ok) body["error"] = {{"code", "PLUGIN_CATALOG_UNAVAILABLE"}, {"message", ensure_utf8(catalog.error)}};
        return with_cors(req, plugins_reply(200, body));
    });

    CROW_ROUTE(app, "/api/plugins/catalog/<string>/icon").methods(crow::HTTPMethod::GET)
    ([this, official, update_base](const crow::request& req, const std::string& key) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        auto image = official->icon(data_dir(), update_base(), key);
        if (image) image->version = key;
        return with_cors(req, plugin_icon_reply(std::move(image), key));
    });

    // 新插件(还没被用户看过的官方插件名)。只读记录、绝不联网;检测由后台线程做。
    CROW_ROUTE(app, "/api/plugins/catalog/news").methods(crow::HTTPMethod::GET)
    ([this](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        return with_cors(req, plugins_reply(200, {{"unseen", plugins::read_catalog_news(data_dir())}}));
    });

    // 用户看过这些新插件(打开了插件页):{ names: [...] },返回剩下的。
    CROW_ROUTE(app, "/api/plugins/catalog/news/seen").methods(crow::HTTPMethod::POST)
    ([this](const crow::request& req) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        auto body = parse_body(req);
        if (!body || !body->contains("names") || !(*body)["names"].is_array()) {
            return with_cors(req, plugins_error(400, "BAD_NAMES", "names must be an array"));
        }
        std::vector<std::string> names;
        for (const auto& item : (*body)["names"]) {
            if (item.is_string()) names.push_back(item.get<std::string>());
        }
        const auto remaining = plugins::acknowledge_catalog_news_file(data_dir(), names);
        if (!remaining) return with_cors(req, plugins_error(500, "PLUGIN_NEWS_SAVE_FAILED", "cannot save plugin news"));
        if (plugin_news) plugin_news->publish_if_changed();
        return with_cors(req, plugins_reply(200, {{"unseen", *remaining}}));
    });

    // 下载不占 plugins_mu,只有落盘安装那一步加锁。
    CROW_ROUTE(app, "/api/plugins/catalog/<string>/install").methods(crow::HTTPMethod::POST)
    ([this, official, update_base, refresh_runtime, installed_report](const crow::request& req, const std::string& key) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto outcome = official->install(data_dir(), update_base(), key, &plugins_mu);
        if (!outcome.ok) {
            return with_cors(req, plugins_error(422, "PLUGIN_INSTALL_FAILED", outcome.error));
        }
        refresh_runtime();
        return with_cors(req, plugins_reply(200, {{"plugin", installed_report(outcome)}, {"updated", outcome.updated}}));
    });

    CROW_ROUTE(app, "/api/plugins/<string>").methods(crow::HTTPMethod::GET)
    ([this, workspace_cwd, add_running_actions](const crow::request& req, const std::string& name) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const auto cwd = workspace_cwd(req);
        if (!cwd) return with_cors(req, plugins_error(404, "UNKNOWN_WORKSPACE", "unknown workspace"));
        auto report = plugins::installed_plugin_report(data_dir(), name, *cwd);
        if (!report) return with_cors(req, plugins_error(404, "PLUGIN_NOT_FOUND", "plugin is not installed"));
        add_running_actions(*report);
        return with_cors(req, plugins_reply(200, {{"plugin", *report}}));
    });

    CROW_ROUTE(app, "/api/plugins/<string>").methods(crow::HTTPMethod::PUT)
    ([this, refresh_runtime, workspace_cwd, add_running_actions](const crow::request& req, const std::string& name) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        auto body = parse_body(req);
        if (!body) return with_cors(req, plugins_error(400, "BAD_JSON", "invalid JSON"));
        const auto cwd = workspace_cwd(req);
        if (!cwd) return with_cors(req, plugins_error(404, "UNKNOWN_WORKSPACE", "unknown workspace"));
        const auto scope = plugins::parse_plugin_scope(body->value("scope", std::string{}));
        if (!scope) return with_cors(req, plugins_error(400, "BAD_SCOPE", "scope must be user, project or local"));
        std::lock_guard<std::mutex> lock(plugins_mu);
        const auto record = plugins::find_installed_plugin(data_dir(), name);
        if (!record) return with_cors(req, plugins_error(404, "PLUGIN_NOT_FOUND", "plugin is not installed"));
        std::string error;
        json changed = json::array();
        if (body->contains("options")) {
            // 与命令行、连接程序、插件程序同一个写入口:敏感值进凭据库,值没变就不写。
            const auto written = plugins::write_plugin_options(data_dir(), name, (*body)["options"]);
            if (!written.ok) return with_cors(req, plugins_error(written.status, written.code, written.error));
            changed = written.changed;
        }
        if (body->contains("enabled") && *scope == plugins::PluginScope::User) {
            if (!(*body)["enabled"].is_boolean()) {
                return with_cors(req, plugins_error(400, "BAD_ENABLED", "enabled must be true or false"));
            }
            if (!plugins::set_plugin_enabled(data_dir(), name, (*body)["enabled"].get<bool>(), &error)) {
                return with_cors(req, plugins_error(500, "PLUGIN_SAVE_FAILED", error));
            }
            if (!(*body)["enabled"].get<bool>() && plugin_actions) plugin_actions->stop_plugin(name);
        } else if (body->contains("enabled")) {
            // 项目 / 本机层:true / false 覆盖,null 删除覆盖(跟随上一级)。
            const json& value = (*body)["enabled"];
            if (!value.is_boolean() && !value.is_null()) {
                return with_cors(req, plugins_error(400, "BAD_ENABLED", "enabled must be true, false or null"));
            }
            if (cwd->empty()) {
                return with_cors(req, plugins_error(400, "WORKSPACE_REQUIRED", "project and local scopes need a workspace"));
            }
            const std::optional<bool> enabled = value.is_null() ? std::nullopt : std::optional<bool>(value.get<bool>());
            if (!plugins::write_workspace_plugin_setting(*cwd, data_dir(), *scope, name, enabled, &error)) {
                return with_cors(req, plugins_error(409, "PLUGIN_SETTINGS_FAILED", error));
            }
        }
        // 启停照旧当场刷新;选项变了由核对线程刷新并广播(check_now 不等下一秒),值没变什么都不做。
        if (body->contains("enabled")) refresh_runtime();
        if (!changed.empty() && plugin_options_watch) plugin_options_watch->check_now();
        auto report = plugins::installed_plugin_report(data_dir(), name, *cwd);
        if (report) add_running_actions(*report);
        return with_cors(req, plugins_reply(200, {{"plugin", report ? *report : json::object()},
                                                  {"changed", changed}}));
    });

    CROW_ROUTE(app, "/api/plugins/<string>").methods(crow::HTTPMethod::DELETE)
    ([this, refresh_runtime](const crow::request& req, const std::string& name) {
        if (auto rejected = require_auth(req)) return std::move(*rejected);
        const char* purge = req.url_params.get("purge");
        std::lock_guard<std::mutex> lock(plugins_mu);
        std::string error;
        if (plugin_actions) plugin_actions->stop_plugin(name);
        if (!plugins::uninstall_plugin(data_dir(), name, purge && std::string(purge) == "1", &error)) {
            return with_cors(req, plugins_error(404, "PLUGIN_UNINSTALL_FAILED", error));
        }
        refresh_runtime();
        return with_cors(req, plugins_reply(200, {{"removed", name}}));
    });
}

void WebServer::Impl::start_plugin_news_watch() {
    if (deps.watch_plugin_catalog && plugin_news) plugin_news->start();
    if (plugin_options_watch) plugin_options_watch->start();
}

// 安装 / 卸载 / 启停 / 改选项之后:让钩子注册表、MCP 运行时与消息通道立即跟上。
// 技能与命令每次读取都看进程快照,不需要额外动作。
void WebServer::Impl::refresh_plugin_runtime_now() {
    PluginRuntimeTargets targets;
    targets.hook_manager = deps.hook_manager;
    targets.mcp_manager = deps.mcp_manager;
    targets.tools = deps.tools;
    targets.session_registry = deps.session_registry;
    targets.app_config = deps.app_config;
    targets.app_config_mutex = &app_config_mu;
    targets.cwd = deps.cwd;
    targets.sync_channels = deps.sync_channel_platforms;
    refresh_plugin_runtime(targets);
}

} // namespace acecode::web

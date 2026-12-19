// routes_channels.cpp — 消息通道(QQ、微信、飞书、钉钉、Telegram、Discord、LINE;openspec add-desktop-im-channels design D12)
//
// 所有接口只接受本机直连(远程 Web 代理转发进来的 127.0.0.2 也拒绝,返回 403),
// 并照常鉴权。凭据只回显尾号;扫码二维码内容只经本机 WS 推送,不写日志。
#include "web/server_impl.hpp"
#include "web/handlers/channels_handler.hpp"

#include "channels/core/figure_renderer.hpp"
#include "channels/core/host.hpp"
#include "channels/core/platforms.hpp"

#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>

namespace acecode::web {
using nlohmann::json;

int WebServer::Impl::broadcast_local_event(const std::string& type, const json& payload) {
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    const auto text = json{{"type", type}, {"timestamp_ms", now}, {"payload", payload}}.dump(
        -1, ' ', false, json::error_handler_t::replace);
    std::lock_guard<std::mutex> lk(ws_mu);
    int delivered = 0;
    for (const auto& [conn, state] : ws_connections) {
        if (!state || !state->trusted_local) continue;
        try {
            conn->send_text(text);
            ++delivered;
        } catch (...) {
        }
    }
    return delivered;
}

void WebServer::Impl::register_channels() {
    const auto respond = [this](const crow::request& req, int status, const json& body) {
        crow::response response(status);
        response.add_header("Content-Type", "application/json");
        response.add_header("Cache-Control", "no-store");
        response.body = body.dump(-1, ' ', false, json::error_handler_t::replace);
        return with_cors(req, std::move(response));
    };
    // 本机直连 + 鉴权 + 宿主可用;不满足时返回要回给客户端的响应。
    const auto gate = [this, respond](const crow::request& req) -> std::optional<crow::response> {
        if (!is_trusted_local_client_address(req.remote_ip_address)) {
            log_unauthorized(req.url, req.remote_ip_address, "channels non-local");
            return respond(req, 403, channel_error_body("LOCAL_ONLY", "消息通道只能在本机设置"));
        }
        if (auto rejected = require_auth(req)) return rejected;
        if (!deps.channel_host) return respond(req, 503, channel_error_body("UNAVAILABLE", "消息通道不可用"));
        return std::nullopt;
    };
    // 宿主操作失败时抛的异常转成响应:未知平台 404,其余 400(消息可直接展示,不含凭据)。
    const auto run = [respond](const crow::request& req, const std::function<json()>& action) {
        try {
            return respond(req, 200, action());
        } catch (const std::invalid_argument& e) {
            return respond(req, 404, channel_error_body("UNKNOWN_PLATFORM", e.what()));
        } catch (const std::exception& e) {
            return respond(req, 400, channel_error_body("CHANNEL_ERROR", e.what()));
        }
    };
    const auto parse_body = [](const crow::request& req) { return json::parse(req.body, nullptr, false); };

    // 消息通道把回复里的图画成图片时,无头浏览器打开的渲染页(visual-render.html)从这里取图的源码。
    // token 一次性、60 秒内有效(figure_renderer.hpp);只给本机直连。
    CROW_ROUTE(app, "/api/visual-render/<string>").methods(crow::HTTPMethod::GET)
    ([this, gate, respond](const crow::request& req, const std::string& token) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        const auto figure = channels::core::find_figure_source(token);
        if (!figure) return respond(req, 404, channel_error_body("NOT_FOUND", "图已过期"));
        return respond(req, 200, *figure);
    });

    CROW_ROUTE(app, "/api/channels").methods(crow::HTTPMethod::Options)
    ([this](const crow::request& req) { return cors_preflight(req); });
    CROW_ROUTE(app, "/api/channels").methods(crow::HTTPMethod::GET)
    ([this, gate, run](const crow::request& req) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        // 刚装好的插件、刚放进连接器目录的清单,打开页面时就该在列表里。
        if (deps.sync_channel_platforms) deps.sync_channel_platforms();
        return run(req, [this] { return deps.channel_host->snapshot(); });
    });

    // 所有通道共用的设置(config.json channels);机主在 IM 里发 /verbose 改的是同一份。
    CROW_ROUTE(app, "/api/channels/settings").methods(crow::HTTPMethod::PUT)
    ([this, gate, run, respond, parse_body](const crow::request& req) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        bool verbose = false;
        std::string error;
        if (!parse_channels_settings_request(parse_body(req), verbose, error))
            return respond(req, 400, channel_error_body("BAD_REQUEST", error));
        return run(req, [this, verbose] {
            deps.channel_host->set_verbose(verbose);
            return deps.channel_host->snapshot();
        });
    });

    CROW_ROUTE(app, "/api/channels/<string>/enabled").methods(crow::HTTPMethod::POST)
    ([this, gate, run, respond, parse_body](const crow::request& req, const std::string& platform) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        bool enabled = false;
        std::string error;
        if (!parse_channel_enabled_request(parse_body(req), enabled, error))
            return respond(req, 400, channel_error_body("BAD_REQUEST", error));
        return run(req, [this, &platform, enabled] {
            deps.channel_host->platform(platform).set_enabled(enabled);
            return deps.channel_host->snapshot();
        });
    });

    CROW_ROUTE(app, "/api/channels/<string>/credentials").methods(crow::HTTPMethod::PUT)
    ([this, gate, run, respond, parse_body](const crow::request& req, const std::string& platform) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        if (!is_channel_platform(platform))
            return respond(req, 404, channel_error_body("UNKNOWN_PLATFORM", "未知的消息通道平台"));
        std::string error;
        const auto credentials = parse_channel_credentials_request(platform, parse_body(req), error);
        if (!credentials) return respond(req, 400, channel_error_body("BAD_REQUEST", error));
        return run(req, [this, &platform, &credentials] {
            deps.channel_host->platform(platform).set_credentials(*credentials);
            return deps.channel_host->snapshot();
        });
    });

    // 扫码绑定(QQ、微信);其他平台返回 404。
    CROW_ROUTE(app, "/api/channels/<string>/bind").methods(crow::HTTPMethod::POST)
    ([this, gate, run](const crow::request& req, const std::string& platform) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        return run(req, [this, &platform] { return deps.channel_host->start_bind(platform); });
    });
    CROW_ROUTE(app, "/api/channels/<string>/bind").methods(crow::HTTPMethod::DELETE)
    ([this, gate, run](const crow::request& req, const std::string& platform) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        return run(req, [this, &platform] {
            if (!deps.channel_host->has_platform(platform)) throw std::invalid_argument("未知的消息通道平台");
            deps.channel_host->cancel_bind(platform);
            return deps.channel_host->bind_state(platform);
        });
    });

    // 机主绑定:Telegram 一次性链接,飞书 / 钉钉 / Discord / LINE 一次性 6 位绑定码。
    CROW_ROUTE(app, "/api/channels/<string>/owner-link").methods(crow::HTTPMethod::POST)
    ([this, gate, run](const crow::request& req, const std::string& platform) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        return run(req, [this, &platform] { return deps.channel_host->owner_link(platform); });
    });

    // 会话右键菜单「消息通道」:把该平台机主的私聊换绑到这个会话。换哪个聊天由服务端决定(只能是机主的
    // 私聊),会话也由服务端按 id 定位;子代理与已归档会话和 IM 里的 /sessions 一样不能切。
    CROW_ROUTE(app, "/api/channels/<string>/sessions/<string>").methods(crow::HTTPMethod::POST)
    ([this, gate, run](const crow::request& req, const std::string& platform, const std::string& session_id) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        const char* workspace = req.url_params.get("workspace");
        return run(req, [this, &platform, &session_id, workspace] {
            auto& runtime = deps.channel_host->platform(platform);
            const auto ws = workspace && *workspace ? resolve_workspace(workspace)
                                                    : std::make_optional(compatibility_workspace());
            const auto entry = deps.session_registry ? deps.session_registry->acquire(session_id) : nullptr;
            auto meta = ws ? find_session_meta_for_workspace(*ws, session_id) : std::nullopt;
            if (!meta && entry && entry->no_workspace) {
                // 还没发过消息的无项目会话只在内存里,磁盘上没有 meta。
                meta.emplace();
                meta->no_workspace = true;
                meta->cwd = entry->cwd;
                meta->parent_session_id = entry->parent_session_id;
            }
            if (!meta || meta->archived || !meta->parent_session_id.empty())
                throw std::runtime_error("这个会话不能连接消息通道");
            rc::RcSessionTarget target;
            target.session_id = session_id;
            target.no_workspace = meta->no_workspace;
            if (!meta->no_workspace) {
                target.workspace_hash = ws->hash;
                target.cwd = ws->cwd;
            } else {
                target.cwd = meta->cwd.empty() ? no_workspace_session_cwd(session_id, no_workspace_cache_root())
                                               : meta->cwd;
            }
            // 标题以内存里的为准(磁盘 meta 可能还没写到最新)。
            target.title = entry && entry->sm ? entry->sm->current_title() : std::string{};
            if (target.title.empty()) target.title = meta->title;
            target.summary = meta->summary;
            runtime.switch_owner_chat(target);
            return deps.channel_host->snapshot();
        });
    });

    // 再点已勾选的平台时只核对现有绑定，无需重新打开会话。
    CROW_ROUTE(app, "/api/channels/<string>/sessions/<string>").methods(crow::HTTPMethod::DELETE)
    ([this, gate, run](const crow::request& req, const std::string& platform, const std::string& session_id) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        return run(req, [this, &platform, &session_id] {
            deps.channel_host->platform(platform).unbind_owner_chat(session_id);
            return deps.channel_host->snapshot();
        });
    });

    // 群聊代答设置(插件平台声明了 watched_groups 才可用,openspec add-channel-platform-plugins D5)。
    CROW_ROUTE(app, "/api/channels/<string>/settings").methods(crow::HTTPMethod::PUT)
    ([this, gate, run, respond, parse_body](const crow::request& req, const std::string& platform) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        const auto body = parse_body(req);
        if (!body.is_object()) return respond(req, 400, channel_error_body("BAD_REQUEST", "请求体必须是 JSON 对象"));
        return run(req, [this, &platform, &body] {
            deps.channel_host->platform(platform).set_settings(body);
            return deps.channel_host->snapshot();
        });
    });

    // 插件报告需要登录时,卡片上的「登录」交给插件的 login 操作(D6)。
    CROW_ROUTE(app, "/api/channels/<string>/login").methods(crow::HTTPMethod::POST)
    ([this, gate, run](const crow::request& req, const std::string& platform) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        return run(req, [this, &platform] {
            const auto* spec = channels::core::find_platform_spec(platform);
            if (!spec) throw std::invalid_argument("未知的消息通道平台");
            if (!spec->plugin) throw std::runtime_error("该平台不需要单独登录");
            deps.channel_host->platform(platform).action("login", json::object());
            return deps.channel_host->snapshot();
        });
    });

    CROW_ROUTE(app, "/api/channels/telegram/remove-webhook").methods(crow::HTTPMethod::POST)
    ([this, gate, run](const crow::request& req) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        return run(req, [this] {
            deps.channel_host->platform("telegram").action("remove_webhook", json::object());
            return deps.channel_host->snapshot();
        });
    });

    CROW_ROUTE(app, "/api/channels/<string>/requests/<string>/<string>").methods(crow::HTTPMethod::POST)
    ([this, gate, run, respond](const crow::request& req, const std::string& platform, const std::string& id,
                                 const std::string& decision) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        if (decision != "approve" && decision != "reject")
            return respond(req, 404, channel_error_body("NOT_FOUND", "未知的操作"));
        return run(req, [this, &platform, &id, &decision] {
            deps.channel_host->platform(platform).approve(id, decision == "approve");
            return deps.channel_host->snapshot();
        });
    });

    CROW_ROUTE(app, "/api/channels/<string>/access/<string>").methods(crow::HTTPMethod::DELETE)
    ([this, gate, run, respond](const crow::request& req, const std::string& platform, const std::string& raw) {
        if (auto rejected = gate(req)) return std::move(*rejected);
        const auto principal = decode_channel_principal(raw);
        if (!principal) return respond(req, 400, channel_error_body("BAD_REQUEST", "授权身份格式不对"));
        return run(req, [this, &platform, &principal] {
            deps.channel_host->platform(platform).revoke(*principal);
            return deps.channel_host->snapshot();
        });
    });
}

} // namespace acecode::web

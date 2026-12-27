// routes_ws.cpp — Route registrations extracted from server.cpp
#include "web/server_impl.hpp"
#include "web/handlers/side_chat_handler.hpp"
#include "utils/uuid.hpp"

namespace acecode::web {

using nlohmann::json;

void WebServer::Impl::register_websocket() {
        CROW_WEBSOCKET_ROUTE(app, "/ws/sessions/<string>")
            .onaccept([this](const crow::request& req, void**) -> bool {
                // 鉴权: ?token=xxx 或 X-ACECode-Token (普通浏览器 WS 没法
                // 设 header,所以 query 是主路径)。跨 origin 的 Desktop/Web
                // 多 daemon 连接即便来自 loopback 也必须带 token。
                std::string header_token;
                auto h = req.get_header_value("X-ACECode-Token");
                if (!h.empty()) header_token = h;
                std::string query_token;
                if (auto t = req.url_params.get("token")) query_token = t;

                auto r = auth_result_for_request(req, header_token, query_token);
                if (r != AuthResult::Allowed) {
                    log_unauthorized(req.url, req.remote_ip_address,
                                       r == AuthResult::NoToken ? "ws no token" : "ws bad token");
                    return false;
                }
                return true;
            })
            .onopen([this](crow::websocket::connection& conn) {
                // Crow WS 的 onopen 不直接传 route 参数;走 hello-binding:
                // 客户端 onopen 后立刻发 {type:"hello", payload:{session_id, since}},
                // handle_ws_message 完成 SessionClient::subscribe 绑定。
                const bool trusted_local = is_trusted_local_client_address(conn.get_remote_ip());
                std::lock_guard<std::mutex> lk(ws_mu);
                auto state = std::make_shared<WsConnState>();
                state->connection = &conn;
                state->trusted_local = trusted_local;
                ws_connections.emplace(&conn, std::move(state));
                LOG_INFO("[ws] connection opened");
            })
            .onmessage([this](crow::websocket::connection& conn,
                                const std::string& data, bool /*is_binary*/) {
                handle_ws_message(conn, data);
            })
            .onclose([this](crow::websocket::connection& conn,
                              const std::string& reason, uint16_t /*code*/) {
                handle_ws_close(conn, reason);
            });
    }

void WebServer::Impl::handle_ws_message(crow::websocket::connection& conn, const std::string& data) {
    json msg;
    try { msg = json::parse(data); }
    catch (...) {
        conn.send_text(R"({"type":"error","payload":{"reason":"bad json"}})");
        return;
    }

    if (!msg.is_object() || !msg.contains("type") || !msg["type"].is_string()) {
        conn.send_text(R"({"type":"error","payload":{"reason":"message type required"}})");
        return;
    }
    auto type = msg["type"].get<std::string>();
    const auto& payload = msg.contains("payload") ? msg["payload"] : json::object();

    std::shared_ptr<WsConnState> state;
    {
        std::lock_guard<std::mutex> lk(ws_mu);
        auto it = ws_connections.find(&conn);
        if (it != ws_connections.end()) state = it->second;
    }
    if (!state) {
        conn.send_text(R"({"type":"error","payload":{"reason":"no connection state"}})");
        return;
    }

    // Side connections are private and deliberately do not send hello or
    // subscribe to the main event stream.
    if (type == "side_chat_start" || type == "side_chat_stop" ||
        type == "side_chat_send_decision") {
        handle_side_chat_message(conn, state, type, payload);
        return;
    }

    if (type == "status_subscribe") {
        auto workspace_hash = payload.value("workspace_hash", std::string{});
        auto sid = payload.value("session_id", std::string{});
        if (workspace_hash.empty() && !sid.empty()) {
            if (auto ws = resolve_session_workspace(sid)) workspace_hash = ws->hash;
        }
        if (workspace_hash.empty()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"missing workspace_hash"}})");
            return;
        }
        auto ws = resolve_workspace(workspace_hash);
        if (!ws.has_value()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"unknown workspace"}})");
            return;
        }
        if (state->status_workspaces.insert(ws->hash).second) {
            send_status_snapshot(conn, *ws);
        }
        return;
    }

    if (type == "status_unsubscribe") {
        auto workspace_hash = payload.value("workspace_hash", std::string{});
        if (!workspace_hash.empty()) {
            if (auto ws = resolve_workspace(workspace_hash)) state->status_workspaces.erase(ws->hash);
            state->status_workspaces.erase(workspace_hash);
        }
        json ack;
        ack["type"] = "status_unsubscribe_ack";
        ack["payload"] = json{{"workspace_hash", workspace_hash}};
        conn.send_text(ack.dump());
        return;
    }

    if (type == "mark_session_read") {
        auto sid = payload.value("session_id", std::string{});
        if (sid.empty()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"missing session_id"}})");
            return;
        }
        auto workspace_hash = payload.value("workspace_hash", std::string{});
        auto ws = resolve_session_workspace(sid, workspace_hash);
        if (!ws.has_value()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"unknown workspace"}})");
            return;
        }
        const std::uint64_t cursor = payload.value("cursor", static_cast<std::uint64_t>(0));
        auto status = mark_session_read_status(sid, ws->hash, ws->cwd, cursor);
        json ack;
        ack["type"] = "mark_session_read_ack";
        ack["session_id"] = sid;
        ack["workspace_hash"] = ws->hash;
        ack["payload"] = status;
        conn.send_text(ack.dump());
        return;
    }

    if (type == "mark_session_unread") {
        auto sid = payload.value("session_id", std::string{});
        if (sid.empty()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"missing session_id"}})");
            return;
        }
        auto workspace_hash = payload.value("workspace_hash", std::string{});
        auto ws = resolve_session_workspace(sid, workspace_hash);
        if (!ws.has_value()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"unknown workspace"}})");
            return;
        }
        auto status = mark_session_unread_status(sid, ws->hash, ws->cwd);
        json ack;
        ack["type"] = "mark_session_unread_ack";
        ack["session_id"] = sid;
        ack["workspace_hash"] = ws->hash;
        ack["payload"] = status;
        conn.send_text(ack.dump());
        return;
    }

    if (type == "hello" || type == "subscribe") {
        auto sid = payload.value("session_id", std::string{});
        std::uint64_t since = payload.value("since", static_cast<std::uint64_t>(0));
        if (sid.empty() || !deps.session_client) {
            conn.send_text(R"({"type":"error","payload":{"reason":"missing session_id"}})");
            return;
        }

        std::string workspace_hash;
        std::string session_cwd;
        std::string parent_session_id;
        if (deps.session_registry) {
            // 页面手里的列表可能比会话释放早几秒:以为它还在内存里,直接来订阅。
            if (auto entry = deps.session_registry->acquire_or_restore(sid)) {
                workspace_hash = entry->workspace_hash;
                session_cwd = entry->cwd;
                parent_session_id = entry->parent_session_id;
            }
        }

        const auto send_subscription_ack = [&] {
            json ack;
            ack["type"]       = type == "hello" ? "hello_ack" : "subscribe_ack";
            ack["session_id"] = sid;
            if (!workspace_hash.empty()) ack["workspace_hash"] = workspace_hash;
            if (!parent_session_id.empty()) {
                ack["parent_session_id"] = parent_session_id;
            }
            ack["payload"] = json{
                {"session_id", sid},
                {"workspace_hash", workspace_hash},
                {"cwd", session_cwd},
            };
            if (!parent_session_id.empty()) {
                ack["payload"]["parent_session_id"] = parent_session_id;
            }
            // 回执带上服务端当前 seq 与分发器实例号:客户端据此发现自己保存的
            // seq 属于已经不存在的实例(daemon 重启 / 会话运行实体重建),
            // 清零游标,不再把新实例的事件当成过期帧丢掉。回放先于回执送达,
            // 所以这里的 seq 不小于本次回放里的任何一帧。
            if (deps.session_registry) {
                if (auto cursor_entry = deps.session_registry->acquire(sid)) {
                    if (cursor_entry->loop) {
                        append_session_event_cursor(ack["payload"], *cursor_entry->loop);
                    }
                }
            }
            conn.send_text(ack.dump());
        };

        // Parent subscription is also the discovery channel for already-running
        // children. This avoids relying on a workspace-wide unknown-session
        // heuristic and covers no-workspace parents.
        const auto send_child_status_snapshots = [&] {
            for (const auto& child : deps.session_client->list_sessions()) {
                if (child.parent_session_id != sid) continue;
                json status_payload{
                    {"session_id", child.id},
                    {"parent_session_id", sid},
                    {"workspace_hash", child.workspace_hash},
                    {"cwd", child.cwd},
                    {"busy", child.busy},
                    {"state", child.busy ? "running" : "read"},
                    {"attention_state", child.busy ? "running" : "read"},
                    {"read_state", child.busy ? "running" : "read"},
                };
                json status;
                status["type"] = "session_status";
                status["timestamp_ms"] = now_unix_ms();
                status["session_id"] = child.id;
                status["parent_session_id"] = sid;
                if (!child.workspace_hash.empty()) {
                    status["workspace_hash"] = child.workspace_hash;
                }
                status["payload"] = std::move(status_payload);
                try { conn.send_text(status.dump()); } catch (...) {}
            }
        };

        // since=0 does not replay EventDispatcher's ring. After the ack (which
        // establishes parent ownership), send seq-less snapshots for unresolved
        // permission and AskUserQuestion interactions. Frontend queues dedupe by
        // request_id and retain close-before-request tombstones.
        const auto send_pending_interaction_snapshots = [&] {
            if (!deps.session_registry) return;
            auto pending_entry = deps.session_registry->acquire(sid);
            if (!pending_entry) return;

            const auto send_snapshot =
                [&](SessionEventKind kind, nlohmann::json req) {
                    req["session_id"] = sid;
                    if (!parent_session_id.empty()) {
                        req["parent_session_id"] = parent_session_id;
                    }
                    if (!workspace_hash.empty()) {
                        req["workspace_hash"] = workspace_hash;
                    }
                    json snapshot;
                    snapshot["type"] = to_string(kind);
                    snapshot["session_id"] = sid;
                    if (!parent_session_id.empty()) {
                        snapshot["parent_session_id"] = parent_session_id;
                    }
                    if (!workspace_hash.empty()) {
                        snapshot["workspace_hash"] = workspace_hash;
                    }
                    snapshot["payload"] = std::move(req);
                    try { conn.send_text(snapshot.dump()); } catch (...) {}
                };

            if (pending_entry->prompter) {
                for (auto& req :
                     pending_entry->prompter->snapshot_pending_requests()) {
                    send_snapshot(SessionEventKind::PermissionRequest,
                                  std::move(req));
                }
            }
            if (pending_entry->ask_prompter) {
                for (auto& req :
                     pending_entry->ask_prompter->snapshot_pending_requests()) {
                    send_snapshot(SessionEventKind::QuestionRequest,
                                  std::move(req));
                }
            }
        };

        const bool replay_from_start = payload.contains("replay_from_start") &&
            payload["replay_from_start"].is_boolean() && payload["replay_from_start"].get<bool>();
        if (replay_from_start) {
            if (auto existing = state->subscriptions.find(sid); existing != state->subscriptions.end()) {
                deps.session_client->unsubscribe_and_wait(sid, existing->second);
                state->subscriptions.erase(existing);
            }
        }
        if (state->subscriptions.find(sid) != state->subscriptions.end()) {
            {
                std::lock_guard<std::mutex> lk(ws_mu);
                state->status_sessions.insert(sid);
            }
            send_subscription_ack();
            send_child_status_snapshots();
            send_pending_interaction_snapshots();
            return;
        }
        const auto subscribe = [&](SessionClient::EventListener listener) {
            return replay_from_start
                ? deps.session_client->subscribe_replay(sid, std::move(listener), since)
                : deps.session_client->subscribe(sid, std::move(listener), since);
        };
        auto sub = subscribe(
            [ref = ws_listener_lifetime.ref(*this), weak_state = std::weak_ptr<WsConnState>(state),
             sid_copy = sid, workspace_hash, session_cwd](const SessionEvent& evt) {
                ref.with([&](Impl& owner) {
                    const auto state = weak_state.lock();
                    if (!state) return;
                    const auto text = session_event_to_json(evt, sid_copy, workspace_hash, session_cwd).dump();
                    try {
                        std::lock_guard<std::mutex> lock(owner.ws_mu);
                        const auto found = owner.ws_connections.find(state->connection);
                        if (found != owner.ws_connections.end() && found->second == state) {
                            state->connection->send_text(text);
                        }
                    } catch (...) {}
                    owner.note_session_event_for_attention(sid_copy, workspace_hash, session_cwd, evt);
                });
            });
        if (sub == 0) {
            conn.send_text(R"({"type":"error","payload":{"reason":"unknown session"}})");
            return;
        }
        if (state->session_id.empty()) state->session_id = sid;
        state->subscriptions[sid] = sub;
        {
            std::lock_guard<std::mutex> lk(ws_mu);
            state->status_sessions.insert(sid);
        }
        send_subscription_ack();
        send_child_status_snapshots();
        send_pending_interaction_snapshots();
        return;
    }

    if (type == "unsubscribe") {
        auto sid = payload.value("session_id", std::string{});
        if (sid.empty()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"missing session_id"}})");
            return;
        }
        auto it = state->subscriptions.find(sid);
        if (it != state->subscriptions.end()) {
            if (deps.session_client) deps.session_client->unsubscribe_and_wait(sid, it->second);
            state->subscriptions.erase(it);
            {
                std::lock_guard<std::mutex> lk(ws_mu);
                state->status_sessions.erase(sid);
            }
            if (state->session_id == sid) {
                state->session_id = state->subscriptions.empty()
                    ? std::string{}
                    : state->subscriptions.begin()->first;
            }
        }
        json ack;
        ack["type"]       = "unsubscribe_ack";
        ack["session_id"] = sid;
        ack["payload"]    = json{{"session_id", sid}};
        conn.send_text(ack.dump());
        return;
    }

    if (state->subscriptions.empty()) {
        conn.send_text(R"({"type":"error","payload":{"reason":"send hello first"}})");
        return;
    }

    auto target_session_id = [&]() -> std::string {
        auto sid = payload.value("session_id", std::string{});
        if (!sid.empty()) return sid;
        if (!state->session_id.empty()) return state->session_id;
        return state->subscriptions.size() == 1 ? state->subscriptions.begin()->first : std::string{};
    };

    if (type == "user_input") {
        auto text = payload.value("text", std::string{});
        auto sid = target_session_id();
        if (sid.empty()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"missing session_id"}})");
            return;
        }
        if (acecode::environment::data_dir_writes_blocked()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"data directory migration in progress"}})");
            return;
        }
        if (deps.session_client && !deps.session_client->send_input(sid, text)) {
            conn.send_text(R"({"type":"error","payload":{"reason":"unknown session"}})");
        }
        return;
    }
    if (type == "decision") {
        auto sid = target_session_id();
        if (sid.empty()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"missing session_id"}})");
            return;
        }
        auto rid = payload.value("request_id", std::string{});
        auto choice_str = payload.value("choice", std::string{"deny"});
        auto choice_opt = parse_permission_choice(choice_str);
        if (!choice_opt.has_value() || rid.empty()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"bad decision"}})");
            return;
        }
        PermissionDecision dec;
        dec.request_id = rid;
        dec.choice     = *choice_opt;
        if (deps.session_client) deps.session_client->respond_permission(sid, dec);
        return;
    }
    if (type == "abort") {
        auto sid = target_session_id();
        if (sid.empty()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"missing session_id"}})");
            return;
        }
        if (deps.session_client) deps.session_client->abort(sid);
        return;
    }
    if (type == "question_answer") {
        auto sid = target_session_id();
        if (sid.empty()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"missing session_id"}})");
            return;
        }
        auto rid = payload.value("request_id", std::string{});
        if (rid.empty()) {
            conn.send_text(R"({"type":"error","payload":{"reason":"bad question_answer"}})");
            return;
        }
        AskUserQuestionResponse resp;
        resp.cancelled = payload.value("cancelled", false);
        if (!resp.cancelled && payload.contains("answers") && payload["answers"].is_array()) {
            for (const auto& a : payload["answers"]) {
                if (!a.is_object()) continue;
                AskUserQuestionAnswer ans;
                ans.question_id = a.value("question_id", std::string{});
                if (a.contains("selected") && a["selected"].is_array()) {
                    for (const auto& s : a["selected"]) {
                        if (s.is_string()) ans.selected.push_back(s.get<std::string>());
                    }
                }
                ans.custom_text = a.value("custom_text", std::string{});
                resp.answers.push_back(std::move(ans));
            }
        }
        if (deps.session_client) {
            deps.session_client->respond_question(sid, rid, resp);
        }
        return;
    }
    if (type == "ping") {
        conn.send_text(R"({"type":"pong"})");
        return;
    }

    conn.send_text(json{{"type", "error"},
                        {"payload", json{{"reason", "unknown type"}, {"got", type}}}}.dump());
}

void WebServer::Impl::handle_ws_close(crow::websocket::connection& conn, const std::string& reason) {
    std::shared_ptr<WsConnState> state;
    {
        std::lock_guard<std::mutex> lk(ws_mu);
        auto it = ws_connections.find(&conn);
        if (it != ws_connections.end()) {
            state = std::move(it->second);
            state->connection = nullptr;
            ws_connections.erase(it);
        }
    }
    if (state) state->side_chat.close();
    if (state && deps.session_client) {
        for (const auto& [sid, sub] : state->subscriptions) {
            deps.session_client->unsubscribe_and_wait(sid, sub);
        }
    }
    LOG_INFO("[ws] connection closed: " + reason);
}

void WebServer::Impl::handle_side_chat_message(
    crow::websocket::connection& conn,
    const std::shared_ptr<WsConnState>& state,
    const std::string& type,
    const json& payload) {
    const std::string request_id = payload.is_object() && payload.contains("request_id") &&
        payload["request_id"].is_string() ? payload["request_id"].get<std::string>() : std::string{};
    const auto send_error = [&](const std::string& code, const std::string& message) {
        conn.send_text(json{{"type", "side_chat_error"}, {"payload", {
            {"request_id", request_id}, {"code", code}, {"message", message}}}}.dump());
    };
    if (type == "side_chat_stop") {
        state->side_chat.stop(request_id);
        return;
    }
    if (type == "side_chat_send_decision") {
        // 迟到 / 重复的作答(请求已结束、卡片已作答)静默忽略:窗口那边自会收到
        // 这次发送的最终结果或请求结束帧。
        const auto decision = parse_side_chat_send_decision(payload);
        if (!decision.error.empty()) {
            send_error("INVALID_SIDE_CHAT_SEND", decision.error);
            return;
        }
        state->side_chat.decide(decision);
        return;
    }
    auto request = parse_side_chat_start(payload);
    if (!request.error.empty()) {
        send_error("INVALID_SIDE_CHAT", request.error);
        return;
    }
    if (!deps.session_registry) {
        send_error("SESSION_REGISTRY_UNAVAILABLE", "session registry unavailable");
        return;
    }

    std::vector<std::shared_ptr<SideChatWorker>> completed;
    {
        std::lock_guard<std::mutex> lock(ws_mu);
        for (auto it = side_chat_workers.begin(); it != side_chat_workers.end();) {
            if ((*it)->finished.load()) {
                completed.push_back(*it);
                it = side_chat_workers.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& worker : completed) {
        if (worker->thread.joinable()) worker->thread.join();
    }

    auto worker = std::make_shared<SideChatWorker>();
    auto* connection = &conn;
    std::lock_guard<std::mutex> lock(ws_mu);
    auto current = ws_connections.find(connection);
    if (current == ws_connections.end() || current->second != state) return;
    if (shutdown_requested.load()) {
        send_error("SIDE_CHAT_UNAVAILABLE", "server is shutting down");
        return;
    }
    worker->request = state->side_chat.start(request.request_id);
    if (!worker->request) {
        send_error("SIDE_CHAT_BUSY", "a side request is already running on this connection");
        return;
    }
    side_chat_workers.push_back(worker);
    try {
        worker->thread = std::thread([this, connection, state, worker,
                                     request = std::move(request)]() mutable {
            const auto send = [&](const std::string& frame_type, json frame_payload, bool final) {
                frame_payload["request_id"] = worker->request->request_id;
                const auto text = json{{"type", frame_type}, {"payload", std::move(frame_payload)}}
                    .dump(-1, ' ', false, json::error_handler_t::replace);
                std::lock_guard<std::mutex> guard(ws_mu);
                auto found = ws_connections.find(connection);
                // Both identities matter: Crow may recycle the address of a
                // closed connection while its provider is still returning.
                if (found == ws_connections.end() || found->second != state) return;
                state->side_chat.deliver(worker->request, final, [&] {
                    try { connection->send_text(text); } catch (...) {}
                });
            };
            try {
                // Resolve the same ownership-checked attachments, image parts and
                // session references as main input, without submitting a main turn.
                const auto resolve_input = [&](const json& input, std::string& text,
                                               json& parts) {
                    auto parsed = parse_session_user_input_request(input.dump(), request.session_id, false);
                    if (!parsed.ok) {
                        send("side_chat_error", {{"code", "INVALID_SIDE_CHAT"}, {"message", parsed.error}}, true);
                        return false;
                    }
                    text = std::move(parsed.input.text);
                    parts = std::move(parsed.input.content_parts);
                    return true;
                };
                bool valid = true;
                if (!request.input.is_null()) {
                    request.options.prepared_input = true;
                    valid = resolve_input(request.input, request.question, request.options.content_parts);
                }
                for (std::size_t index = 0; valid && index < request.history.size(); ++index) {
                    if (!request.history_inputs[index].is_null()) {
                        valid = resolve_input(request.history_inputs[index], request.history[index].content,
                                              request.history[index].content_parts);
                    }
                }
                if (!valid) {
                    worker->finished.store(true);
                    return;
                }
                // 侧边模型要发到主会话:先把草稿推给窗口等用户确认(可改写),确认后
                // 按主会话状态送达,结果同时推给窗口与回填给模型。
                const auto send_to_main = [&](const ToolCall& call, const std::string& message,
                                              const std::atomic<bool>*) -> ToolResult {
                    if (!deps.session_client) {
                        return {"[Error] Sending to the main session is unavailable here.", false};
                    }
                    const std::string send_id = "send-" + generate_uuid();
                    worker->request->send_gate.open(send_id);
                    send("side_chat_send_request", {{"send_id", send_id}, {"call_id", call.id},
                                                    {"message", message}}, false);
                    const auto decision =
                        worker->request->send_gate.wait(worker->request->cancellation.aborted);
                    if (!decision) {
                        return {"The side chat stopped before the user answered; nothing was sent.",
                                false};
                    }
                    if (!decision->send) {
                        send("side_chat_send_result", {{"send_id", send_id}, {"status", "cancelled"}},
                             false);
                        return {"The user chose not to send this message to the main session.", true};
                    }
                    const auto delivery = deps.session_client->send_side_chat_message(
                        request.session_id, decision->message);
                    send("side_chat_send_result", {{"send_id", send_id},
                                                   {"status", side_chat_delivery_name(delivery.status)},
                                                   {"message", delivery.message}}, false);
                    return side_chat_send_tool_result(delivery, decision->message != message);
                };
                request.options.on_retry = [&](const SideChatRetryNotice& notice) {
                    send("side_chat_reset", {{"retry", side_chat_retry_payload(notice)}}, false);
                };
                auto result = deps.session_registry->stream_side_chat(
                    request.session_id, request.question, request.history,
                    worker->request->cancellation, [&](const std::string& delta, bool reset) {
                        send(reset ? "side_chat_reset" : "side_chat_delta",
                             reset ? json::object() : json{{"delta", delta}}, false);
                    }, [&](const SideChatToolEvent& tool) {
                        send("side_chat_tool", {{"call_id", tool.call_id}, {"name", tool.name},
                             {"target", tool.target}, {"status", tool.status}}, false);
                    }, send_to_main, request.options);
                if (result.response.status == SideQuestionStatus::Ok) {
                    send("side_chat_done", {{"answer", result.response.answer},
                                            {"cancelled", result.cancelled}}, true);
                } else {
                    send("side_chat_error", {{"code", result.code.empty()
                        ? side_chat_error_code(result.response.status) : result.code},
                        {"message", result.response.error}}, true);
                }
            } catch (const std::exception& error) {
                send("side_chat_error", {{"code", "SIDE_CHAT_FAILED"}, {"message", error.what()}}, true);
            } catch (...) {
                send("side_chat_error", {{"code", "SIDE_CHAT_FAILED"},
                     {"message", "side chat failed"}}, true);
            }
            worker->finished.store(true);
        });
    } catch (...) {
        state->side_chat.deliver(worker->request, true, {});
        side_chat_workers.pop_back();
        send_error("SIDE_CHAT_UNAVAILABLE", "could not start side request");
    }
}

void WebServer::Impl::stop_side_chat_workers() {
    std::vector<std::shared_ptr<SideChatWorker>> workers;
    {
        std::lock_guard<std::mutex> lock(ws_mu);
        workers.swap(side_chat_workers);
    }
    for (auto& worker : workers) worker->request->cancellation.cancel();
    for (auto& worker : workers) {
        if (worker->thread.joinable()) worker->thread.join();
    }
}

} // namespace acecode::web

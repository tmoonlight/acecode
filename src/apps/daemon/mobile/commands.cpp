#include "present.hpp"
#include "agent/agent_loop.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "utils/logger.hpp"
#include "utils/uuid.hpp"
#include "web/server.hpp"

namespace acecode::daemon {
using namespace ace::mobile;
namespace {
// The modes the desktop composer offers. Plan is entered by the model.
std::optional<PermissionMode> selectable_mode(const std::string& name) {
    const auto mode = PermissionManager::parse_mode_name(name);
    if (!mode || *mode == PermissionMode::Plan) return std::nullopt;
    return mode;
}
} // namespace

void SessionBridge::set_mode(const Json& request) {
    const auto mode = selectable_mode(text(request,"mode"));
    if (!local_ || !mode || watch_.empty() || text(request,"watch") != watch_ ||
        text(request,"workspace") != workspace_ || text(request,"session") != session_ ||
        !open(workspace_,session_) || !registry_.set_permission_mode(session_,*mode))
        throw std::runtime_error("mode unavailable");
    mode_.clear(); // The next poll confirms the mode now in force.
}

std::string SessionBridge::create(const SessionGroup& target, const Json& request, const std::string& id) {
    SessionOptions options;
    options.cwd = target.cwd;
    options.workspace_hash = target.hash;
    options.no_workspace = target.tasks;
    options.inherit_dangerous_mode = false;
    // Phones start in Auto: edits inside the project proceed, and only what
    // leaves it comes back as a confirmation the phone can answer.
    const auto mode = selectable_mode(text(request,"mode","auto"));
    options.permission_mode = local_ ? PermissionManager::mode_name(mode.value_or(PermissionMode::Auto)) : "default";
    options.preset_session_id = generate_uuid_v7();
    if (local_) {
        options.model_name = text(request,"model");
        options.expert_id = text(request,"expert");
        if (const auto level = text(request,"reasoning"); !level.empty()) options.reasoning_effort = level;
        // Like the desktop: the next new session starts with this choice.
        if (!options.model_name.empty())
            server_.local_request("PUT","/api/config/last-selected-model",{},{{"name",options.model_name}});
    }
    server_.prepare_new_session(options);
    ledger_.finish(grant_,id,"unknown",options.preset_session_id);
    return client_.create_session(options);
}

Json SessionBridge::action(const Json& request) {
    const auto kind = text(request,"type"), id = text(request,"operation");
    const auto workspace = text(request,"workspace");
    const auto target = group(workspace);
    auto session = text(request,"session");
    const auto content = text(request,"text");
    const bool create = kind == "create";
    // Rewriting the last message, or asking again with it as it stands.
    const bool edit = kind == "edit", again = kind == "retry";
    const bool chat = create || edit || kind == "send" || kind == "steer";
    const bool respond = kind == "decision" || kind == "answer";
    auto reject = [&](const std::string& error) {
        return Json{{"type","ack"},{"operation",id},{"state","rejected"},{"error",error}};
    };
    if (id.empty() || (!chat && !respond && !again && kind != "stop") || !target || ((edit || again) && !local_) ||
        request.contains("cwd") || request.contains("path") || request.contains("permission_mode") ||
        request.contains("dangerous") || request.contains("command") || (create && !session.empty()))
        return reject("denied");
    const bool attached = request.contains("attachments") && !request.at("attachments").empty();
    if (attached && (!local_ || kind == "steer" || edit)) return reject("denied");
    if (chat && (content.size() > 65536 || content.find('\0') != std::string::npos ||
        (!attached && content.find_first_not_of(" \t\r\n") == std::string::npos))) return reject("bad_request");

    auto previous = ledger_.begin(grant_,request,now());
    if (!previous.empty()) return previous;
    auto finish = [&](const std::string& state, const std::string& error = "") {
        return ledger_.finish(grant_,id,state,session,error);
    };
    if (create) {
        try {
            session = this->create(*target,request,id);
        } catch (const std::exception& error) {
            LOG_WARN(std::string("[mobile] session not created: ") + error.what());
            return finish("rejected","setting");
        }
    }
    auto entry = open(workspace,session);
    if (!entry) return finish("rejected","denied");
    if (chat && local_) {
        const auto sent = submit(*entry,request,id);
        if (sent.later) return {};
        if (sent.error.empty()) return finish(create || sent.command ? "committed" : "accepted");
        if (create) registry_.destroy(session,entry.get());
        return finish("rejected",sent.error);
    }
    if (chat) {
        UserInput input;
        input.text = content;
        input.metadata["client_message_id"] = id;
        if (kind == "steer") {
            const auto sent = client_.steer_input(session,text(request,"turn"),input);
            return sent.accepted() ? finish("accepted") : finish("rejected","stale_turn");
        }
        if (entry->loop->is_busy() || entry->loop->has_queued_user_work()) return finish("rejected","busy");
        if (!client_.send_input(session,input)) {
            if (create) registry_.destroy(session,entry.get());
            return finish("rejected","unavailable");
        }
        // Session allocation is committed, the actual message has a separate
        // client_message_id in history for subsequent reconciliation.
        return finish(create ? "committed" : "accepted");
    }
    if (again) {
        const auto reply = server_.local_request("POST","/api/sessions/" + session + "/messages/retry",{},
            {{"expected_user_message_id",text(request,"message")}});
        return reply.ok() ? finish("accepted") : finish("rejected","not_latest");
    }
    if (kind == "stop") {
        if (!entry->loop->stop_turn(text(request,"turn"))) return finish("rejected","stale_turn");
        return finish("accepted");
    }
    auto key = text(request,"request");
    if (key.empty()) return finish("rejected","bad_request");
    for (const auto& item : pending(*entry)) {
        if (text(item,"request") != key) continue;
        if (kind == "decision" && text(item,"kind") == "approval") {
            const auto choice = text(request,"choice");
            const bool always = choice == "allow_session" && local_ && flag(item,"repeatable");
            if (choice != "deny" && (!flag(item,"safe") || (choice != "allow" && !always)))
                return finish("rejected","denied");
            client_.respond_permission(session,{key,always ? PermissionDecisionChoice::AllowSession :
                choice == "allow" ? PermissionDecisionChoice::Allow : PermissionDecisionChoice::Deny});
            // The prompter emits the winning decision, including a desktop race.
            return finish("accepted");
        }
        if (kind == "answer" && text(item,"kind") == "question") {
            auto response = presentation::answer(item,request);
            if (!response) return finish("rejected","bad_request");
            if (client_.respond_question(session,key,*response) == QuestionResponseStatus::Accepted)
                return finish("committed");
        }
    }
    return finish("closed","closed");
}
} // namespace acecode::daemon

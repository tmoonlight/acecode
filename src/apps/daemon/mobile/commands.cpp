#include "present.hpp"
#include "agent/agent_loop.hpp"
#include "session_host/local_session_client.hpp"
#include "session/session_manager.hpp"
#include "utils/uuid.hpp"
#include <set>

namespace acecode::daemon {
using namespace ace::mobile;
Json SessionBridge::action(const Json& request) {
    const auto kind = text(request,"type"), id = text(request,"operation");
    const auto workspace = text(request,"workspace"), directory = path(workspace);
    auto session = text(request,"session");
    const auto content = text(request,"text");
    const bool create = kind == "create";
    const bool chat = create || kind == "send" || kind == "steer";
    const bool respond = kind == "decision" || kind == "answer";
    auto reject = [&](const std::string& error) {
        return Json{{"type","ack"},{"operation",id},{"state","rejected"},{"error",error}};
    };
    if (id.empty() || (!chat && !respond && kind != "stop") || directory.empty() ||
        request.contains("cwd") || request.contains("path") || request.contains("permission_mode") ||
        request.contains("dangerous") || request.contains("command") || (create && !session.empty()))
        return reject("denied");
    if (chat && (content.empty() || content.size() > 65536 || content.find('\0') != std::string::npos ||
        content.find_first_not_of(" \t\r\n") == std::string::npos)) return reject("bad_request");

    auto previous = ledger_.begin(grant_,request,now());
    if (!previous.empty()) return previous;
    auto finish = [&](const std::string& state, const std::string& error = "") {
        return ledger_.finish(grant_,id,state,session,error);
    };
    if (create) {
        SessionOptions opts;
        opts.cwd = directory;
        opts.inherit_dangerous_mode = false;
        opts.permission_mode = "default";
        opts.preset_session_id = generate_uuid_v7();
        session = opts.preset_session_id;
        finish("unknown");
        session = client_.create_session(opts);
    }
    auto entry = open(workspace,session);
    if (!entry) return finish("rejected","denied");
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
            if (!flag(item,"safe") || (choice != "allow" && choice != "deny")) return finish("rejected","denied");
            client_.respond_permission(session,{key,choice == "allow" ?
                PermissionDecisionChoice::Allow : PermissionDecisionChoice::Deny});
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

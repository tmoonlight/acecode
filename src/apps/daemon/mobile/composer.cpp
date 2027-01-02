#include "present.hpp"
#include "agent/agent_loop.hpp"
#include "config/saved_models.hpp"
#include "session/attachment_store.hpp"
#include "session/session_manager.hpp"
#include "session/thread_goal_store.hpp"
#include "session/session_storage.hpp"
#include "session_host/follow_up_prompt.hpp"
#include "session_host/session_registry.hpp"
#include "tool/background_tasks.hpp"
#include "web/handlers/builtin_command_handler.hpp"
#include "web/server.hpp"
#include <algorithm>
#include <cctype>

// The composer of the desktop, served to the phone. Everything is read and
// changed through the routes the desktop itself uses, so a choice means the
// same in both places. The phone sends names it was given, never a path or a
// route.
namespace acecode::daemon {
using namespace ace::mobile;
namespace {
constexpr size_t match_limit = 50;

Json rows(const Json& body, const char* key = nullptr) {
    const auto& list = key && body.is_object() && body.contains(key) ? body.at(key) : body;
    return list.is_array() ? list : Json::array();
}

// Account models are saved as "(acecode:7) aurora".
std::string model_label(const std::string& name) {
    const auto end = name.rfind("(acecode:",0) == 0 ? name.find(") ") : std::string::npos;
    if (end == std::string::npos) return name;
    const auto id = name.substr(end + 2);
    return id == "aurora" ? "Aurora" : id == "moonlight" ? "Moonlight" : id == "starrylight" ? "Starrylight" : id;
}

// The thinking depths a model offers, by the rule of the desktop composer
// (web/src/lib/modelReasoning.js). Empty when there is nothing to choose.
Json depths(const std::string& provider, const Json& options, const std::string& chosen) {
    if (!options.is_object() || !flag(options,"supported") || (provider != "openai" && provider != "anthropic")) return Json::object();
    const auto levels = rows(options,"supported_efforts");
    const bool on = flag(options,"mandatory") || flag(options,options.contains("enabled") ? "enabled" : "default_enabled");
    if (!on || levels.empty()) return Json::object();
    const bool known = std::find(levels.begin(),levels.end(),chosen) != levels.end();
    return {{"levels",levels},{"chosen",known ? chosen : ""},
            {"standard",text(options,"effort",text(options,"default_effort"))}};
}

// The commands the desktop runs itself instead of handing to the model.
constexpr std::pair<const char*, const char*> builtins[] = {
    {"init","分析此代码库并生成（或改进）AGENTS.md"},
    {"compact","压缩对话历史记录"},
    {"goal","创建、查看、暂停、恢复、编辑或清除目标"},
    {"plan","进入计划模式，或开始规划所描述的任务"},
    {"lsp","显示语言服务器状态"},
    {"sandbox","显示沙盒状态，或切换本会话的沙盒开关"},
    {"memory","列出、查看、删除记忆，或整理记忆摘要"},
    {"swarm","查看或切换蜂群模式"},
    {"advisor","选择本会话的顾问模型"}};

// "/goal finish the report" is {"goal","finish the report"}. Anything else,
// skills included, is an ordinary message.
std::optional<std::pair<std::string,std::string>> builtin(const std::string& content) {
    const auto start = content.find_first_not_of(" \t\r\n");
    if (start == std::string::npos || content[start] != '/') return std::nullopt;
    const auto end = std::min(content.find_first_of(" \t\r\n",start),content.size());
    auto name = content.substr(start + 1,end - start - 1);
    std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!web::is_supported_builtin_command(name)) return std::nullopt;
    const auto rest = content.find_first_not_of(" \t\r\n",end);
    return std::pair{name,rest == std::string::npos ? std::string() : content.substr(rest)};
}

std::string lower(std::string value) {
    std::transform(value.begin(),value.end(),value.begin(),[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

// Stay below the project. The route checks again after resolving links.
bool inside(const std::string& path) {
    if (path.find('\\') != std::string::npos || path.find(':') != std::string::npos || path.rfind('/',0) == 0) return false;
    return ("/" + path + "/").find("/../") == std::string::npos;
}
} // namespace

// What a message can choose from. Addresses, keys and paths stay here.
Json SessionBridge::options(const Json& request) {
    const auto workspace = text(request,"workspace");
    const auto target = group(workspace);
    if (!local_ || !target) throw std::runtime_error("options unavailable");
    auto models = Json::array(), commands = Json::array(), experts = Json::array();
    for (const auto& item : rows(server_.local_request("GET","/api/models",{{"session_models","1"}}).body)) {
        const auto name = text(item,"name");
        if (name.empty()) continue;
        Json row = {{"name",name},{"label",model_label(name)},{"account",flag(item,"managed")},
                    {"reasoning",depths(text(item,"provider"),item.value("reasoning",Json()),"")}};
        if (item.contains("input_multiplier") && item.at("input_multiplier").is_number()) row["rate"] = item.at("input_multiplier");
        models.push_back(std::move(row));
    }
    const auto preferred = server_.local_request("GET","/api/config/default-model").body;
    const auto known = server_.local_request("GET","/api/commands",{{"workspace",target->hash}}).body;
    for (const auto& [name, detail] : builtins)
        commands.push_back({{"name",name},{"detail",detail},{"group","builtin"}});
    const auto add = [&](const char* key, const char* group) {
        for (const auto& item : rows(known,key)) {
            const auto name = text(item,"name");
            if (name.empty() || web::is_supported_builtin_command(name)) continue;
            commands.push_back({{"name",name},{"detail",presentation::one_line(text(item,"description"),200)},
                {"group",!text(item,"plugin").empty() ? "plugin" : text(item,"source") == "project" ? "project" : group}});
        }
    };
    if (known.is_object() && known.contains("commands")) add("commands","command");
    if (known.is_object() && known.contains("skills")) add("skills","skill");
    std::vector<std::pair<std::string,std::string>> scope;
    if (!target->hash.empty()) scope.emplace_back("workspace",target->hash);
    const auto people = server_.local_request("GET","/api/experts",scope).body;
    if (people.is_object() && people.contains("experts")) {
        for (const auto& item : rows(people,"experts")) {
            const auto profession = text(item,"profession");
            experts.push_back({{"id",text(item,"id")},{"name",text(item,"display_name")},{"team",text(item,"type") == "team"},
                {"detail",presentation::one_line(profession.empty() ? text(item,"description") : profession,200)}});
        }
    }
    // What a new session starts with, also when the chosen one is gone or nobody chose.
    auto model = text(preferred,"last_selected_model",text(preferred,"name"));
    if (!models.empty() && std::none_of(models.begin(),models.end(),
            [&model](const Json& row) { return text(row,"name") == model; })) model = text(models.front(),"name");
    return {{"type","options"},{"workspace",workspace},{"models",std::move(models)},{"commands",std::move(commands)},
            {"experts",std::move(experts)},{"model",std::move(model)}};
}

// Files below the session's directory and other sessions, for "@".
Json SessionBridge::mention(const Json& request) {
    const auto target = group(text(request,"workspace"));
    const auto query = text(request,"query"), session = text(request,"session");
    if (!local_ || !target || query.size() > 1024) throw std::runtime_error("mention unavailable");
    auto files = Json::array(), sessions = Json::array();
    bool partial = false;
    auto root = target->cwd;
    if (!session.empty()) {
        const auto entry = open(target->id,session);
        root = entry ? entry->loop->cwd() : std::string();
    }
    const auto slash = query.rfind('/');
    const auto directory = slash == std::string::npos ? std::string() : query.substr(0,slash);
    const auto wanted = lower(slash == std::string::npos ? query : query.substr(slash + 1));
    if (!root.empty() && inside(query)) {
        auto found = rows(server_.local_request("GET","/api/files",{{"cwd",root},{"path",directory}}).body);
        std::vector<Json> kept;
        for (const auto& item : found)
            if (lower(text(item,"name")).find(wanted) != std::string::npos) kept.push_back(item);
        std::stable_sort(kept.begin(),kept.end(),[](const Json& a,const Json& b) {
            const bool left = text(a,"kind") == "dir", right = text(b,"kind") == "dir";
            return left != right ? left : lower(text(a,"name")) < lower(text(b,"name"));
        });
        if (kept.size() > match_limit) kept.resize(match_limit);
        for (const auto& item : kept)
            files.push_back({{"path",text(item,"path",text(item,"name"))},{"folder",text(item,"kind") == "dir"}});
    }
    // Sessions of every project, so only for a device that may see them all.
    if (everything_ && slash == std::string::npos) {
        const auto page = server_.local_request("GET","/api/session-search/sessions",
            {{"q",query},{"limit",query.empty() ? "11" : "20"}}).body;
        if (page.is_object() && page.contains("sessions")) {
            const auto progress = page.value("progress",Json::object());
            partial = progress.contains("complete") && !flag(progress,"complete");
            for (const auto& item : rows(page,"sessions")) {
                auto title = text(item,"title");
                if (title.empty()) title = text(item,"summary");
                if (text(item,"id") == session || title.empty()) continue;
                sessions.push_back({{"session_id",text(item,"id")},{"workspace_hash",text(item,"workspace_hash")},
                    {"no_workspace",flag(item,"no_workspace")},{"title",presentation::one_line(title,120)},
                    {"workspace_name",flag(item,"no_workspace") ? std::string("任务") : text(item,"workspaceName")}});
            }
        }
    }
    return {{"type","matches"},{"id",text(request,"id")},{"files",std::move(files)},{"sessions",std::move(sessions)},{"partial",partial}};
}

// One change to the watched session. The next controls frame confirms it.
Json SessionBridge::configure(const Json& request) {
    if (!local_ || watch_.empty() || text(request,"watch") != watch_ || text(request,"workspace") != workspace_ ||
        text(request,"session") != session_ || !open(workspace_,session_)) throw std::runtime_error("setting unavailable");
    const auto route = "/api/sessions/" + session_;
    web::LocalReply reply;
    if (request.contains("model")) {
        reply = server_.local_request("POST",route + "/model",{},{{"name",text(request,"model")}});
    } else if (request.contains("reasoning")) {
        const auto level = text(request,"reasoning");
        reply = server_.local_request("POST",route + "/reasoning",{},{{"effort",level.empty() ? Json() : Json(level)}});
    } else if (request.contains("expert")) {
        const auto expert = text(request,"expert");
        reply = expert.empty() ? server_.local_request("DELETE",route + "/expert") :
                                 server_.local_request("PUT",route + "/expert",{},{{"expert_id",expert}});
    } else if (request.contains("goal")) {
        const auto change = text(request,"goal");
        if (change != "pause" && change != "resume" && change != "clear") throw std::runtime_error("unknown change");
        reply = server_.local_request("POST",route + "/commands",{},{{"name","goal"},{"args",change}});
    }
    controls_.clear();
    controls_due_ = {};
    goal_due_ = true;
    return reply.ok() ? Json() : Json{{"type","error"},{"watch",watch_},{"error","setting"}};
}

// The next message the desktop would suggest. It is written up to 15 seconds
// after the turn has ended, so keep looking for a while without waiting for it.
const std::string& SessionBridge::suggestion(const SessionEntry& entry) {
    if (entry.loop->is_busy()) {
        suggestion_.clear();
        suggestion_until_ = {};
        turn_ended_ = true;
        return suggestion_;
    }
    if (std::exchange(turn_ended_,false)) {
        const auto context = entry.sm ? read_follow_up_context(
            SessionStorage::session_path(entry.sm->current_project_dir(),session_)) : std::nullopt;
        completion_ = context ? context->completion_key : std::string();
        suggestion_.clear();
        suggestion_until_ = completion_.empty() ? Clock::time_point{} : Clock::now() + std::chrono::seconds(25);
    }
    if (suggestion_.empty() && Clock::now() < suggestion_until_)
        suggestion_ = text(server_.local_request("POST","/api/sessions/" + session_ + "/follow-up-prompt",{},
            {{"completion_key",completion_},{"wait",false}}).body,"prompt");
    return suggestion_;
}

// What the composer shows for the session now open.
Json SessionBridge::controls(const SessionEntry& entry) {
    const auto model = registry_.current_model_state(session_).value_or(SessionModelState{});
    const auto shown = entry.sm ? entry.sm->display_snapshot() : SessionDisplaySnapshot{};
    if (std::exchange(goal_due_,false)) {
        goal_ = Json();
        const auto store = entry.sm ? entry.sm->existing_goal_store() : nullptr;
        if (const auto goal = store ? store->get_thread_goal(session_) : std::nullopt) {
            goal_ = {{"objective",presentation::one_line(goal->objective,600)},{"status",to_string(goal->status)},
                     {"used",goal->tokens_used},{"seconds",goal->time_used_seconds},{"updated",goal->updated_at_ms}};
            if (goal->token_budget) goal_["budget"] = *goal->token_budget;
        }
    }
    int running = 0;
    for (const auto& task : entry.loop->background_tasks().list()) running += task.state == BackgroundTaskState::Running;
    Json frame = {{"type","controls"},{"watch",watch_},{"model",{{"name",model.name},{"label",model_label(model.name)}}},
        {"reasoning",depths(model.provider,model.reasoning ? model_reasoning_options_to_json(*model.reasoning) : Json(),
                            model.reasoning_effort.value_or(""))},
        {"swarm",shown.swarm_mode.empty() ? "off" : shown.swarm_mode},
        {"expert",{{"id",entry.expert_id},{"name",entry.expert ? entry.expert->display_name : entry.expert_id}}},
        {"goal",goal_},{"suggestion",suggestion(entry)},{"background",running}};
    if (entry.sm) {
        if (const auto worktree = entry.sm->active_worktree(); worktree.active()) frame["branch"] = worktree.worktree_branch;
        auto plan = Json::array();
        for (const auto& step : entry.sm->current_todos()) {
            if (plan.size() >= 100) break;
            plan.push_back({{"text",presentation::one_line(step.content,300)},{"state",step.status}});
        }
        if (!plan.empty()) frame["plan"] = std::move(plan);
    }
    if (shown.last_token_usage.has_data && model.context_window > 0)
        frame["usage"] = {{"used",shown.last_token_usage.prompt_tokens},{"limit",model.context_window}};
    return frame;
}

// Hands a message to the desktop's own route, which expands skills, reads the
// referenced sessions and applies the swarm mode.
SessionBridge::Sent SessionBridge::submit(const SessionEntry& entry, const Json& request, const std::string& id) {
    const auto content = text(request,"text");
    const auto route = "/api/sessions/" + entry.id;
    const auto attachments = request.value("attachments",Json::array());
    const auto references = request.value("references",Json::array());
    if (const auto command = builtin(content)) {
        // A command changes the session. It cannot stand in for a message.
        if (text(request,"type") == "edit") return {"plain_command"};
        if (!attachments.empty() || !references.empty()) return {"plain_command"};
        const auto reply = server_.local_request("POST",route + "/commands",{},
            {{"name",command->first},{"args",command->second},{"display_text",content}});
        // Nothing in the conversation answers for a command, so it is done here.
        return {reply.ok() ? "" : "command",true};
    }
    const auto kind = text(request,"type");
    const auto turn = kind == "steer" ? text(request,"turn") : std::string();
    if (turn.empty() && (entry.loop->is_busy() || entry.loop->has_queued_user_work())) return {"busy"};
    Json body = {{"text",content},{"client_message_id",id}};
    if (!attachments.empty()) {
        auto saved = store(attachments,entry);
        if (!saved) return {"bad_request"};
        body["attachments"] = std::move(*saved);
    }
    if (!references.empty()) {
        if (!everything_ || !references.is_array() || references.size() > 16) return {"denied"};
        body["session_references"] = references;
    }
    if (const auto mode = text(request,"swarm"); !mode.empty()) body["swarm_mode"] = mode == "off" ? Json(false) : Json(mode);
    if (!turn.empty()) body["expected_turn_id"] = turn;
    if (kind == "edit") {
        body["expected_user_message_id"] = text(request,"message");
        body["restore_files"] = flag(request,"restore");
        const auto reply = server_.local_request("POST",route + "/messages/edit",{},body);
        return {reply.ok() ? "" : text(reply.body,"error") == "FILES_NOT_RESTORED" ? "files_kept" : "not_latest"};
    }
    if (kind == "create" && flag(request,"worktree")) {
        body["worktree"] = {{"create",true},{"base",text(request,"base")}};
        const bool started = later([web = std::ref(server_), route = route + "/messages", body = std::move(body)] {
            const auto reply = web.get().local_request("POST",route,{},body);
            return Json{{"ok",reply.ok()}};
        },[id, session = entry.id](SessionBridge& bridge, const Json& result) {
            // The first message waited for the checkout. Without one there is
            // nothing to keep.
            if (flag(result,"ok")) return bridge.ledger_.finish(bridge.grant_,id,"committed",session);
            bridge.registry_.destroy(session,bridge.registry_.acquire(session).get());
            return bridge.ledger_.finish(bridge.grant_,id,"rejected",session,"worktree");
        });
        return {started ? "" : "unavailable",false,started};
    }
    const auto reply = server_.local_request("POST",route + (turn.empty() ? "/messages" : "/turn/steer"),{},body);
    if (reply.ok()) return {};
    return {!turn.empty() ? "stale_turn" : reply.status == 409 ? "conflict" : reply.status == 400 ? "bad_request" : "unavailable"};
}
} // namespace acecode::daemon

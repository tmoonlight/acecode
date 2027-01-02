#include "present.hpp"
#include "media_shelf.hpp"
#include "agent/agent_loop.hpp"
#include "session_host/session_registry.hpp"
#include "tool/background_tasks.hpp"
#include "utils/utf8_path.hpp"
#include "web/server.hpp"
#include <algorithm>
#include <filesystem>

// What the menus of the desktop sidebar and its side panels do, for the phone:
// pin, rename and archive, search, changes against git, background tasks, a copy
// of the conversation. All of it runs through the desktop's own routes. The
// phone names sessions by the catalog and files by an id it was given.
namespace acecode::daemon {
using namespace ace::mobile;
namespace {
constexpr size_t row_limit = 100;
constexpr size_t diff_limit = 512 * 1024;

const Json& list(const Json& body, const char* key) {
    static const Json none = Json::array();
    const auto it = body.is_object() ? body.find(key) : body.end();
    return body.is_object() && it != body.end() && it->is_array() ? *it : none;
}

std::string title_of(const Json& item) {
    auto title = text(item,"title");
    return presentation::one_line(title.empty() ? text(item,"summary") : title,160);
}

// The hunks of one file, without the header git puts above them.
Json patch_lines(const std::string& patch, bool& complete) {
    auto lines = Json::array();
    size_t budget = diff_limit;
    bool started = false;
    for (size_t start = 0; start < patch.size();) {
        const auto end = std::min(patch.find('\n',start),patch.size());
        auto line = patch.substr(start,end - start);
        start = end + 1;
        started = started || line.rfind("@@",0) == 0;
        if (!started || line.rfind("\\ No newline",0) == 0) continue;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() + 8 > budget) {
            complete = false;
            break;
        }
        budget -= line.size() + 8;
        lines.push_back(std::move(line));
    }
    return lines;
}

Json replied(const std::string& id, Json body) {
    if (!body.is_object()) body = {{"error","unavailable"}};
    body.update({{"type","reply"},{"id",id}});
    return body;
}
} // namespace

bool SessionBridge::later(std::function<Json()> work, Answer answer) {
    auto job = jobs_.start([work = std::move(work)] {
        try { return work(); } catch (const std::exception&) { return Json(); }
    });
    if (!job) return false;
    waiting_.push_back({std::move(job),std::move(answer)});
    return true;
}

void SessionBridge::answered(Json& out) {
    for (auto it = waiting_.begin(); it != waiting_.end();) {
        if (!it->job->done.load()) { ++it; continue; }
        auto item = std::move(*it);
        it = waiting_.erase(it);
        if (auto frame = item.answer(*this,std::move(item.job->result)); !frame.is_null()) out.push_back(std::move(frame));
    }
}

// Archived sessions of every section, newest first.
std::function<Json()> SessionBridge::archive() const {
    return [web = std::ref(server_), groups = groups_] {
        std::vector<Json> rows;
        for (const auto& [id, group] : groups) {
            const auto body = group.tasks ?
                web.get().local_request("GET","/api/sessions",{{"archived","1"},{"scope","no-workspace"}}).body :
                web.get().local_request("GET","/api/workspaces/" + group.hash + "/sessions",{{"archived","1"}}).body;
            if (!body.is_array()) continue;
            for (const auto& item : body) {
                if (!text(item,"parent_session_id").empty() || flag(item,"no_workspace") != group.tasks) continue;
                rows.push_back({{"id",text(item,"id")},{"workspace",id},{"title",title_of(item)},{"updated",text(item,"updated_at")}});
            }
        }
        std::sort(rows.begin(),rows.end(),[](const Json& a, const Json& b) { return text(a,"updated") > text(b,"updated"); });
        if (rows.size() > row_limit) rows.resize(row_limit);
        return Json{{"sessions",rows}};
    };
}

// Titles first, then what the user once wrote.
std::function<Json()> SessionBridge::found(const std::string& query) const {
    std::map<std::string,std::string> places;
    for (const auto& [id, group] : groups_) places[group.tasks ? std::string() : group.hash] = id;
    return [web = std::ref(server_), places = std::move(places), query] {
        auto rows = Json::array();
        std::map<std::string,size_t> seen;
        bool partial = false;
        const auto add = [&rows, &seen, &places](const Json& item) {
            const auto place = places.find(flag(item,"no_workspace") ? std::string() : text(item,"workspace_hash"));
            const auto id = text(item,"id");
            if (place == places.end() || id.empty()) return;
            const auto snippet = presentation::one_line(text(item.value("search_match",Json::object()),"snippet"),300);
            // Found by its name before. What was written in it says more.
            if (const auto known = seen.find(id); known != seen.end()) {
                if (!snippet.empty()) rows[known->second]["snippet"] = snippet;
                return;
            }
            if (rows.size() >= row_limit) return;
            seen.emplace(id,rows.size());
            rows.push_back({{"id",id},{"workspace",place->second},{"title",title_of(item)},{"updated",text(item,"updated_at")},
                {"busy",flag(item,"busy")},{"snippet",snippet}});
        };
        for (const auto& [route, key] : {std::pair{"/api/session-search/sessions","sessions"},{"/api/session-search/user-messages","matches"}}) {
            const auto body = web.get().local_request("GET",route,{{"q",query},{"limit","40"},{"request_id","phone"}}).body;
            for (const auto& item : list(body,key)) add(item);
            const auto progress = body.is_object() ? body.value("progress",Json::object()) : Json::object();
            partial = partial || (progress.contains("complete") && !flag(progress,"complete"));
        }
        return Json{{"sessions",std::move(rows)},{"partial",partial}};
    };
}

std::function<Json()> SessionBridge::changes(const std::string& cwd, const std::string& path,
                                              const std::string& scope) const {
    return [web = std::ref(server_), cwd, path, scope] {
        const auto reply = web.get().local_request("GET", path.empty() ? "/api/git/changes" : "/api/git/diff",
            {{"cwd",cwd},{"path",path},{"base","HEAD"},{"scope",scope},{"below_cwd","1"}});
        if (!reply.ok()) return Json{{"error","unavailable"}};
        if (path.empty()) return reply.body;
        const auto patch = text(reply.body,"patch");
        bool complete = true;
        auto lines = patch_lines(patch,complete);
        return Json{{"scope",scope},{"lines",std::move(lines)},{"complete",complete}};
    };
}

Json SessionBridge::manage(const SessionGroup& target, const Json& request) {
    const auto session = text(request,"session"), change = text(request,"change");
    const auto meta = server_.outlined_session(target.hash,session);
    // Archived rows are no longer in the outline's pages but still belong to it.
    if (!meta || !meta->parent_session_id.empty()) return {{"error","denied"}};
    web::LocalReply reply;
    if (change == "rename") {
        const auto title = text(request,"title");
        if (title.find_first_not_of(" \t\r\n") == std::string::npos || title.size() > 1024) return {{"error","bad_request"}};
        reply = server_.local_request("PUT",target.tasks ? "/api/sessions/" + session + "/title" :
            "/api/workspaces/" + target.hash + "/sessions/" + session + "/title",{},{{"title",title}});
    } else if (change == "pin" || change == "unpin" || change == "archive" || change == "unarchive" || change == "read" || change == "unread") {
        Json item = {{"session_id",session}};
        if (target.tasks) item["no_workspace"] = true; else item["workspace_hash"] = target.hash;
        reply = server_.local_request("POST","/api/session-batch",{},{{"action",change},{"items",Json::array({item})}});
        if (reply.ok() && reply.body.value("succeeded",0) != 1) return {{"error","denied"}};
    } else return {{"error","bad_request"}};
    refresh_ = {}; // The list the phone shows follows with the next poll.
    return reply.ok() ? Json{{"ok",true}} : Json{{"error","denied"}};
}

Json SessionBridge::background(SessionEntry& entry, const Json& request) {
    const auto id = text(request,"task");
    auto rows = Json::array();
    for (const auto& task : entry.loop->background_tasks().list()) {
        if (!id.empty() && task.id != id) continue;
        const bool running = task.state == BackgroundTaskState::Running;
        rows.push_back({{"id",task.id},{"agent",task.kind == BackgroundTaskKind::Agent},{"state",background_task_state_name(task.state)},
            {"title",presentation::one_line(task.title.empty() ? task.command : task.title,300)},{"command",task.command.substr(0,task.command.size() < 4096 ? std::string::npos : 0)},
            {"started",task.started_at_ms},{"ended",running ? 0 : task.ended_at_ms}});
    }
    if (id.empty()) {
        std::stable_sort(rows.begin(),rows.end(),[](const Json& a, const Json& b) {
            const bool left = a.at("state") == "running", right = b.at("state") == "running";
            return left != right ? left : a.at("started") > b.at("started");
        });
        return {{"tasks",std::move(rows)}};
    }
    if (rows.empty()) return {{"error","missing"}};
    const auto route = "/api/sessions/" + entry.id + "/background-tasks/" + id;
    if (flag(request,"stop")) return server_.local_request("POST",route + "/stop").ok() ? Json{{"ok",true}} : Json{{"error","denied"}};
    const auto reply = server_.local_request("GET",route + "/output",{{"tail","32768"}});
    return {{"tasks",std::move(rows)},{"output",text(reply.body,"output")}};
}

// A new session with the conversation up to one row, or with all of it.
std::function<Json()> SessionBridge::copied(SessionEntry& entry, const Json& request) {
    Json body = {{"whole",true}};
    if (const auto row = text(request,"row"); !row.empty()) {
        // Reply ids repeat when texts do, so say which one was meant.
        read_history(entry);
        const auto at = std::find_if(history_.rbegin(),history_.rend(),[&row](const Json& item) { return text(item,"id") == row; });
        if (at == history_.rend()) return {};
        const auto index = static_cast<size_t>(history_.rend() - at) - 1;
        std::string before, after;
        size_t repeats = 0;
        for (size_t i = index; i-- > 0 && before.empty();)
            if (text(history_[i],"kind") == "user") before = text(history_[i],"id");
        for (size_t i = index + 1; i < history_.size() && after.empty(); ++i) {
            if (text(history_[i],"kind") == "user") after = text(history_[i],"id");
            else repeats += text(history_[i],"id") == row;
        }
        const auto slash = row.rfind('/');
        body = {{"at_message_id",slash == std::string::npos ? row : row.substr(slash + 1)},
                {"position",{{"after_user_message_id",before},{"before_user_message_id",after},{"same_id_after",repeats}}}};
    }
    return [web = std::ref(server_), route = "/api/sessions/" + entry.id + "/fork", body = std::move(body)] {
        const auto reply = web.get().local_request("POST",route,{},body);
        return reply.ok() ? reply.body : Json::object();
    };
}

Json SessionBridge::postpone(const std::string& id, std::function<Json()> work, Answer shape) {
    if (!work) return replied(id,{{"error","missing"}});
    const bool started = later(std::move(work),[id, shape = std::move(shape)](SessionBridge& bridge, Json result) {
        return replied(id,shape && result.is_object() ? shape(bridge,std::move(result)) : std::move(result));
    });
    return started ? Json() : replied(id,{{"error","busy"}});
}

// How a film could be watched on a slow way: what it is, or with level a version
// made smaller. The phone asks for that one again and again until it is ready,
// which is also what keeps the work going, and then fetches it like any file.
Json SessionBridge::video(const Json& request) {
    const auto id = text(request,"id"), level = text(request,"level"), path = named(text(request,"file"));
    if (path.empty()) return replied(id,{{"error","missing"}});
    if (level.empty())
        return postpone(id,[shelf = std::ref(jobs_.videos), path, foreign = flag(request,"foreign")] { return shelf.get().info(path,foreign); });
    auto answer = made(jobs_.videos.level(path,level),path,"_" + level + "p.mp4");
    answer["level"] = level;
    return replied(id,std::move(answer));
}

// A version that was made leaves as a file to fetch, without its path.
Json SessionBridge::made(Json answer, const std::string& path, const std::string& ending) {
    const auto file = text(answer,"path");
    if (file.empty()) return answer;
    answer.erase("path");
    std::error_code ec;
    answer["file"] = {{"id",offer(file)},{"name",path_to_utf8(path_from_utf8(path).stem()) + ending},{"path",""},
                      {"size",std::filesystem::file_size(path_from_utf8(file),ec)}};
    return answer;
}

// {topic, id, ...} is answered by {type: reply, id, ...}, at once or later.
Json SessionBridge::desk(const Json& request) {
    const auto id = text(request,"id"), topic = text(request,"topic");
    if (!local_ || !identifier(id,32)) throw std::runtime_error("not offered");
    const auto reply = [&id](Json body) { return replied(id,std::move(body)); };
    if (topic == "archived") return postpone(id,archive());
    if (topic == "search") {
        const auto query = text(request,"query");
        return query.empty() || query.size() > 512 ? reply({{"sessions",Json::array()}}) : postpone(id,found(query));
    }
    const auto target = group(text(request,"workspace"));
    if (!target) return reply({{"error","denied"}});
    if (topic == "manage") return reply(manage(*target,request));
    if (topic == "files") {
        const auto query = text(request,"query");
        if (query.empty()) return reply(browse(*target,request));
        const auto cwd = root(request,*target);
        if (cwd.empty() || query.size() > 512) return reply({{"error","bad_request"}});
        return search_files(id,cwd,query);
    }
    if (topic == "branches") {
        if (target->cwd.empty()) return reply(Json::object());
        return postpone(id,[web = std::ref(server_), cwd = target->cwd] { return web.get().local_request("GET","/api/git/info",{{"cwd",cwd}}).body; },
            [](SessionBridge&, Json info) { return Json{{"branch",text(info,"branch")},{"branches",list(info,"branches")}}; });
    }
    const auto entry = open(target->id,text(request,"session"));
    if (!entry) return reply({{"error","denied"}});
    if (topic == "video") return video(request);
    if (topic == "picture") {
        const auto path = named(text(request,"file"));
        if (path.empty()) return reply({{"error","missing"}});
        return postpone(id,[path] { return smaller_picture(path); },
            [path](SessionBridge& bridge, Json answer) { return bridge.made(std::move(answer),path,".jpg"); });
    }
    if (topic == "locate") return reply(locate({{"link",text(request,"link")},{"root",entry->loop->cwd()}}));
    if (topic == "background") return reply(background(*entry,request));
    if (topic == "changes") {
        const auto scope = text(request,"scope","uncommitted");
        if (scope != "uncommitted" && scope != "staged" && scope != "unstaged" && scope != "branch")
            return reply({{"error","bad_request"}});
        const auto file = text(request,"file");
        const auto known = media_.find(file);
        const auto cwd = entry->loop->cwd();
        if (!file.empty() && (known == media_.end() || known->second.rfind(cwd + "\n",0) != 0)) return reply({{"error","missing"}});
        if (!file.empty()) return postpone(id,changes(cwd,known->second.substr(cwd.size() + 1),scope));
        return postpone(id,changes(cwd,{},scope),[cwd,scope,watch = watch_](SessionBridge& bridge, Json body) {
            if (bridge.watch_ != watch) return Json{{"error","missing"}};
            if (!body.contains("files")) return Json{{"error","unavailable"}};
            auto files = Json::array();
            for (const auto& item : list(body,"files")) {
                const auto path = text(item,"path");
                if (path.empty() || path.rfind("../",0) == 0) continue;
                // Kept with its directory: this id names a diff, not a download.
                files.push_back({{"id",bridge.offer(cwd + "\n" + path)},{"path",path},{"status",text(item,"status")},{"binary",flag(item,"binary")},
                    {"additions",item.value("additions",0)},{"deletions",item.value("deletions",0)}});
            }
            return Json{{"scope",scope},{"branch",text(body,"branch")},{"files",std::move(files)},{"complete",!flag(body,"truncated")}};
        });
    }
    if (topic == "copy") return postpone(id,copied(*entry,request),[workspace = target->id](SessionBridge& bridge, Json body) {
        bridge.refresh_ = {};
        return text(body,"session_id").empty() ? Json{{"error","unavailable"}} :
            Json{{"session",text(body,"session_id")},{"workspace",workspace},{"title",text(body,"title")},{"prompt",text(body,"restored_prompt")}};
    });
    if (topic == "withdraw") {
        const auto sent = server_.local_request("POST","/api/sessions/" + entry->id + "/turn/steer/withdraw",{},
            {{"client_message_id",text(request,"operation")}});
        return reply(sent.ok() ? Json{{"ok",true}} : Json{{"error","closed"}});
    }
    return reply({{"error","unknown"}});
}
} // namespace acecode::daemon

#include "sessions.hpp"
#include "agent/agent_loop.hpp"
#include "memory/memory_paths.hpp"
#include "session_host/session_registry.hpp"
#include "utils/encoding.hpp"
#include "utils/utf8_path.hpp"
#include "web/server.hpp"
#include <algorithm>
#include <filesystem>

// The files of a project, one folder at a time. A folder or file is named by the
// id its row had, never by a path. Links in a reply are the one exception: the
// text of the link says which file, and it must lie inside the project.
namespace acecode::daemon {
using namespace ace::mobile;
namespace {
constexpr size_t folder_limit = 1000;
constexpr size_t offered_limit = 20000;

std::string file_name(const std::string& path) { return path.substr(path.find_last_of("/\\") + 1); }

// "src/a.cpp:12:3" and "src/a.cpp#L12" name src/a.cpp, line 12.
int cut_line(std::string& link) {
    const auto digits = [](const std::string& part) { return !part.empty() && part.size() < 8 && part.find_first_not_of("0123456789") == std::string::npos; };
    if (const auto mark = link.rfind("#L"); mark != std::string::npos) {
        const auto value = link.substr(mark + 2,link.find('-',mark) == std::string::npos ? std::string::npos : link.find('-',mark) - mark - 2);
        link.resize(mark);
        return digits(value) ? std::stoi(value) : 0;
    }
    int line = 0;
    for (int part = 0; part < 2; ++part) {
        const auto colon = link.rfind(':');
        if (colon == std::string::npos || !digits(link.substr(colon + 1))) break;
        line = std::stoi(link.substr(colon + 1));
        link.resize(colon);
    }
    return line;
}
} // namespace

std::string SessionBridge::offer(const std::string& path) {
    if (media_.size() >= offered_limit) media_.clear();
    const auto id = offered_as(path);
    media_[id] = path;
    return id;
}
std::string SessionBridge::offered_as(const std::string& path) const { return digest(grant_ + "/media/" + path).substr(0,32); }

// Where the open session works, which may be a worktree, or the project itself.
std::string SessionBridge::root(const Json& request, const SessionGroup& target) {
    const auto session = text(request,"session");
    if (session.empty()) return target.cwd;
    const auto entry = open(target.id,session);
    return entry ? entry->loop->cwd() : std::string();
}

Json SessionBridge::browse(const SessionGroup& target, const Json& request) {
    const auto base = root(request,target);
    const auto folder = text(request,"folder");
    std::string below;
    if (!folder.empty()) {
        const auto known = media_.find(folder);
        // Folders are kept below their root, on their own line.
        if (known == media_.end() || known->second.rfind(base + "\n",0) != 0) return {{"error","missing"}};
        below = known->second.substr(base.size() + 1);
    }
    if (base.empty()) return {{"error","missing"}};
    const auto reply = server_.local_request("GET","/api/files",{{"cwd",base},{"path",below},{"show_hidden",text(request,"hidden") == "1" ? "1" : "0"}});
    if (!reply.ok() || !reply.body.is_array()) return {{"error","missing"}};
    std::vector<Json> rows;
    for (const auto& item : reply.body) {
        const auto name = text(item,"name");
        const auto path = text(item,"path",below.empty() ? name : below + "/" + name);
        const bool inside = text(item,"kind").rfind("dir",0) == 0;
        rows.push_back({{"id",offer(inside ? base + "\n" + path : base + "/" + path)},{"name",name},{"path",path},{"folder",inside},
                        {"size",item.value("size",uint64_t(0))},{"modified",item.value("modified_ms",int64_t(0))}});
    }
    std::stable_sort(rows.begin(),rows.end(),[](const Json& a, const Json& b) { return flag(a,"folder") && !flag(b,"folder"); });
    const bool complete = rows.size() <= folder_limit;
    if (!complete) rows.resize(folder_limit);
    return {{"files",rows},{"path",below},{"complete",complete}};
}

Json SessionBridge::locate(const Json& request) {
    const auto base = text(request,"root");
    auto link = text(request,"link");
    if (link.rfind("file://",0) == 0) link.erase(0,7);
    const int line = cut_line(link);
    if (base.empty() || link.empty() || link.size() > 4096 || link.find('\0') != std::string::npos) return {{"error","missing"}};
    std::error_code ec;
    const auto directory = path_from_utf8(base);
    const auto path = std::filesystem::weakly_canonical(directory / path_from_utf8(link),ec); // An absolute link replaces the base.
    if (ec || !is_within_directory(path,directory)) return {{"error","outside"}};
    if (!std::filesystem::is_regular_file(path,ec)) return {{"error","missing"}};
    const auto size = std::filesystem::file_size(path,ec);
    const auto shown = ensure_utf8(path_to_utf8(path));
    if (ec) return {{"error","missing"}};
    return {{"file",{{"id",offer(path_to_utf8(path))},{"name",file_name(shown)},{"path",link},{"size",size}}},{"line",line}};
}
} // namespace acecode::daemon

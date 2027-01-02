#include "sessions.hpp"
#include "media_shelf.hpp"
#include "memory/memory_paths.hpp"
#include "session/session_outputs_index.hpp"
#include "session_host/session_registry.hpp"
#include "utils/encoding.hpp"
#include "utils/utf8_path.hpp"
#include "web/server.hpp"
#include <filesystem>
#include <fstream>

namespace acecode::daemon {
using namespace ace::mobile;
namespace {
// The phone asks for one piece at a time, so a large file never fills the
// relay's queue or delays an approval behind it.
constexpr uint64_t smallest_piece = 32 * 1024;
constexpr uint64_t largest_piece = 384 * 1024;
// A phone decides itself how much of a long video it takes.
constexpr uint64_t file_limit = uint64_t(4) * 1024 * 1024 * 1024;
} // namespace

// The same list as "产物" in the desktop summary panel, newest first.
Json SessionBridge::outputs(const SessionEntry& entry) {
    auto rows = Json::array();
    files_.clear();
    for (const auto& file : server_.session_output_files(entry)) {
        const auto path = ensure_utf8(file.path);
        const auto id = digest(grant_ + "/" + session_ + "/" + path).substr(0,32);
        files_[id] = file.path;
        rows.push_back({{"id",id},{"name",path.substr(path.find_last_of("/\\") + 1)},
                        {"path",file.relative.empty() ? path : ensure_utf8(file.relative)},
                        {"size",file.size},{"modified",file.modified_ms}});
    }
    return {{"type","outputs"},{"watch",watch_},{"files",std::move(rows)}};
}

std::string SessionBridge::named(const std::string& id) const {
    const auto produced = files_.find(id), other = media_.find(id);
    if (produced != files_.end()) return produced->second;
    if (const auto root = project_roots_.find(id); root != project_roots_.end() &&
        (other == media_.end() || !is_within_directory(path_from_utf8(other->second),path_from_utf8(root->second)))) return {};
    // Ids with a line break name folders and diffs.
    if (other != media_.end()) return other->second.find('\n') == std::string::npos ? other->second : std::string();
    // A phone goes on with a smaller version where the last connection ended.
    for (auto& path : media_shelf::paths()) if (offered_as(path) == id) return path;
    return {};
}

Json SessionBridge::file(const Json& request) {
    const auto id = text(request,"file");
    const auto offset = request.value("offset",uint64_t(0));
    if (const auto before = reading_.find(id); before != reading_.end()) {
        // Much later it was not the way that took so long.
        const auto took = Clock::now() - before->second;
        if (took < std::chrono::milliseconds(700)) piece_ = std::min(piece_ * 2,largest_piece);
        else if (took > std::chrono::seconds(2) && took < std::chrono::seconds(30)) piece_ = std::max(piece_ / 2,smallest_piece);
        reading_.erase(before);
    }
    // A phone that is back asks at once, maybe before the list went out again.
    if (!files_.count(id) && !media_.count(id) && outputs_due_)
        if (const auto entry = watched_.lock()) outputs(*entry);
    const auto name = named(id);
    const auto fail = [&](const char* reason) {
        return Json{{"type","file"},{"watch",watch_},{"file",id},{"error",reason}};
    };
    if (!local_ || watch_.empty() || text(request,"watch") != watch_ || name.empty() ||
        !open(workspace_,session_)) return fail("denied");
    std::error_code ec;
    const auto path = path_from_utf8(name);
    const auto size = std::filesystem::is_regular_file(path,ec) ? std::filesystem::file_size(path,ec) : uintmax_t(-1);
    if (ec || size == uintmax_t(-1) || offset > size) return fail("missing");
    if (size > file_limit) return fail("too_large");
    std::ifstream stream(path,std::ios::binary);
    stream.seekg(static_cast<std::streamoff>(offset));
    const auto length = request.value("length",uint64_t(0)); // No more than the phone has use for.
    Json::binary_t::container_type data(static_cast<size_t>(std::min<uint64_t>({piece_,size - offset,length ? length : piece_})));
    stream.read(reinterpret_cast<char*>(data.data()),static_cast<std::streamsize>(data.size()));
    if (!stream || static_cast<size_t>(stream.gcount()) != data.size()) {
        if (!data.empty()) return fail("missing");
    }
    if (reading_.size() > 64) reading_.clear();
    reading_[id] = Clock::now();
    return {{"type","file"},{"watch",watch_},{"file",id},{"offset",offset},{"size",size},
            {"data",Json::binary(std::move(data))}};
}
} // namespace acecode::daemon

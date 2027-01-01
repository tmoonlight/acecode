#include "sessions.hpp"
#include "session/session_outputs_index.hpp"
#include "session_host/session_registry.hpp"
#include "utils/base64.hpp"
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
constexpr uint64_t file_limit = 100 * 1024 * 1024;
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

Json SessionBridge::file(const Json& request) {
    const auto id = text(request,"file");
    const auto offset = request.value("offset",uint64_t(0));
    if (const auto before = reading_.find(id); before != reading_.end()) {
        if (before->second.next == offset) {
            const auto took = Clock::now() - before->second.sent;
            if (took < std::chrono::milliseconds(700)) piece_ = std::min(piece_ * 2,largest_piece);
            else if (took > std::chrono::seconds(2)) piece_ = std::max(piece_ / 2,smallest_piece);
        }
        reading_.erase(before);
    }
    // A phone that is back asks at once, maybe before the list went out again.
    if (!files_.count(id) && !media_.count(id) && outputs_due_)
        if (const auto entry = watched_.lock()) outputs(*entry);
    const auto produced = files_.find(id), other = media_.find(id);
    // Ids with a line break name folders and diffs.
    const auto name = produced != files_.end() ? produced->second : other != media_.end() ? other->second : std::string();
    const auto fail = [&](const char* reason) {
        return Json{{"type","file"},{"watch",watch_},{"file",id},{"error",reason}};
    };
    if (!local_ || watch_.empty() || text(request,"watch") != watch_ || name.empty() || name.find('\n') != std::string::npos ||
        !open(workspace_,session_)) return fail("denied");
    std::error_code ec;
    const auto path = path_from_utf8(name);
    const auto size = std::filesystem::is_regular_file(path,ec) ? std::filesystem::file_size(path,ec) : uintmax_t(-1);
    if (ec || size == uintmax_t(-1) || offset > size) return fail("missing");
    if (size > file_limit) return fail("too_large");
    std::ifstream stream(path,std::ios::binary);
    stream.seekg(static_cast<std::streamoff>(offset));
    std::string data(static_cast<size_t>(std::min<uint64_t>(piece_,size - offset)),'\0');
    stream.read(data.data(),static_cast<std::streamsize>(data.size()));
    if (!stream || static_cast<size_t>(stream.gcount()) != data.size()) {
        if (!data.empty()) return fail("missing");
    }
    if (offset + data.size() < size) reading_[id] = {offset + data.size(),Clock::now()};
    return {{"type","file"},{"watch",watch_},{"file",id},{"offset",offset},{"size",size},
            {"data",base64_encode(data)}};
}
} // namespace acecode::daemon

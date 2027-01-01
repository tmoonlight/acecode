#include "sessions.hpp"
#include "image/image_processor.hpp"
#include "session/attachment_store.hpp"
#include "session/output_attachments.hpp"
#include "session/session_storage.hpp"
#include "session_host/session_registry.hpp"
#include "utils/logger.hpp"

namespace acecode::daemon {
using namespace ace::mobile;
namespace {
constexpr size_t max_files = 8;
constexpr size_t piece_limit = 512 * 1024;
} // namespace

// One piece per request, in order. The answer names the next offset, so a phone
// that lost the connection starts that file over instead of guessing.
Json SessionBridge::upload(const Json& request) {
    const auto id = text(request,"id");
    const auto fail = [&](const char* reason) {
        uploads_.erase(id);
        return Json{{"type","uploaded"},{"id",id},{"error",reason}};
    };
    const auto offset = request.value("offset",uint64_t(0)), size = request.value("size",uint64_t(0));
    if (!local_ || !identifier(id,32)) return fail("denied");
    if (!size || size > kMaxAttachmentBytes) return fail("too_large");
    if (!offset) {
        uploads_.erase(id);
        if (uploads_.size() >= max_files) return fail("too_many");
        auto name = text(request,"name");
        name = name.substr(name.find_last_of("/\\") + 1);
        if (name.empty() || name.size() > 255) name = "file";
        uploads_[id] = {std::move(name),text(request,"mime"),{},size};
    }
    const auto it = uploads_.find(id);
    if (it == uploads_.end() || it->second.bytes.size() != offset || it->second.size != size) return fail("restart");
    if (!request.contains("data") || !request.at("data").is_binary()) return fail("bad_request");
    const auto& data = request.at("data").get_binary();
    if (data.empty() || data.size() > piece_limit || offset + data.size() > size) return fail("bad_request");
    it->second.bytes.append(reinterpret_cast<const char*>(data.data()),data.size());
    return {{"type","uploaded"},{"id",id},{"offset",it->second.bytes.size()}};
}

// The files become ordinary session attachments: images reach a model that can
// see, everything else is stored next to the session for the tools to open.
std::optional<Json> SessionBridge::store(const Json& ids, const SessionEntry& entry) {
    if (!ids.is_array() || ids.size() > max_files) return std::nullopt;
    for (const auto& id : ids) {
        const auto it = id.is_string() ? uploads_.find(id.get<std::string>()) : uploads_.end();
        if (it == uploads_.end() || it->second.bytes.size() != it->second.size) return std::nullopt;
    }
    auto saved = Json::array();
    const auto directory = SessionStorage::get_project_dir(entry.cwd);
    for (const auto& id : ids) {
        auto file = std::move(uploads_.extract(id.get<std::string>()).mapped());
        if (const auto actual = image::image_mime_from_bytes(file.bytes); !actual.empty()) file.mime = actual;
        std::string error;
        const auto stored = save_attachment(directory,entry.id,file.name,file.mime,file.bytes,&error);
        if (!stored) {
            LOG_WARN("[mobile] attachment not saved: " + error);
            return std::nullopt;
        }
        saved.push_back(attachment_to_json(*stored));
    }
    return saved;
}
} // namespace acecode::daemon

#include "slides_document.hpp"

#include "mtime_tracker.hpp"
#include "slides/pptx_check.hpp"
#include "slides/slides_file.hpp"
#include "utils/logger.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace acecode {
namespace {

std::optional<std::string> read_bytes(const std::string& path) {
    std::ifstream in(path_from_utf8(path), std::ios::binary);
    if (!in) return std::nullopt;
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) return std::nullopt;
    return bytes;
}

} // namespace

bool is_slides_path(const std::string& path) {
    auto extension = path_to_utf8(path_from_utf8(path).extension());
    for (auto& c : extension) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return extension == ".pptx";
}

std::optional<std::string> read_slides_file(const std::string& path) {
    const auto guard = MtimeTracker::instance().acquire_write_guard(path);
    return read_bytes(path);
}

SlidesUpdate update_slides_file(const SlidesUpdateRequest& request) {
    const auto guard = MtimeTracker::instance().acquire_write_guard(request.path);
    SlidesUpdate out;
    const auto current = read_bytes(request.path);
    if (!current) return out;
    out.revision = sha256_hex(*current);
    if (!request.expected_revision.empty() && out.revision != request.expected_revision) {
        out.status = SlidesUpdate::Status::Conflict;
        return out;
    }
    auto next = request.change(*current, out.detail);
    if (!next) {
        out.status = SlidesUpdate::Status::Declined;
        return out;
    }
    auto prepared = slides::prepare_for_save(std::move(*next), *current, request.tag_languages);
    if (!prepared.problems.empty() || prepared.bytes.empty()) {
        out.status = SlidesUpdate::Status::Rejected;
        out.detail = prepared.problems.empty() ? prepared.error : prepared.problems.front();
        LOG_WARN("[slides] refused to save " + request.path + ": " + out.detail);
        return out;
    }
    if (prepared.bytes != *current) {
        if (request.before_write) request.before_write();
        if (slides::write_slides_file(request.path, prepared.bytes, slides::SlidesFileMode::Replace)) {
            out.status = SlidesUpdate::Status::Busy;
            return out;
        }
        out.written = true;
        out.revision = sha256_hex(prepared.bytes);
    }
    out.status = SlidesUpdate::Status::Saved;
    return out;
}

SlidesUpdate create_slides_file(const std::string& path, const std::string& bytes, const std::function<void()>& before_write) {
    const auto guard = MtimeTracker::instance().acquire_write_guard(path);
    SlidesUpdate out;
    std::error_code ec;
    if (std::filesystem::exists(path_from_utf8(path), ec)) {
        out.status = SlidesUpdate::Status::Conflict;
        return out;
    }
    if (bytes.empty()) return out;
    if (before_write) before_write();
    const auto parent = path_from_utf8(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    if (ec) return out;
    ec = slides::write_slides_file(path, bytes, slides::SlidesFileMode::Create);
    if (ec) {
        if (ec == std::errc::file_exists) out.status = SlidesUpdate::Status::Conflict;
        return out;
    }
    out.status = SlidesUpdate::Status::Saved;
    out.written = true;
    out.revision = sha256_hex(bytes);
    return out;
}

} // namespace acecode

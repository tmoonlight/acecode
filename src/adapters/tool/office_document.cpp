#include "office_document.hpp"

#include "mtime_tracker.hpp"
#include "ooxml/document_file.hpp"
#include "utils/logger.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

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

std::string lowercase_extension(const std::string& path) {
    auto extension = path_to_utf8(path_from_utf8(path).extension());
    for (auto& c : extension) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return extension;
}

std::optional<std::string> read_document_file(const std::string& path) {
    const auto guard = MtimeTracker::instance().acquire_write_guard(path);
    return read_bytes(path);
}

DocumentUpdate update_document_file(const DocumentUpdateRequest& request) {
    const auto guard = MtimeTracker::instance().acquire_write_guard(request.path);
    DocumentUpdate out;
    const auto current = read_bytes(request.path);
    if (!current) return out;
    out.revision = sha256_hex(*current);
    const auto& expected = request.expected_revision;
    if (!expected.empty() && (expected.size() < kDocumentRevisionLength || out.revision.compare(0, expected.size(), expected) != 0)) {
        out.status = DocumentUpdate::Status::Conflict;
        return out;
    }
    auto next = request.change(*current, out.detail);
    if (!next) {
        out.status = DocumentUpdate::Status::Declined;
        return out;
    }
    auto prepared = request.prepare(std::move(*next), *current);
    if (!prepared.problems.empty() || prepared.bytes.empty()) {
        out.status = DocumentUpdate::Status::Rejected;
        out.detail = prepared.problems.empty() ? prepared.error : prepared.problems.front();
        LOG_WARN("[documents] refused to save " + request.path + ": " + out.detail);
        return out;
    }
    if (prepared.bytes != *current) {
        if (request.before_write) request.before_write();
        // 外部程序不共用这把锁。等临时文件完整落盘后再检查，Windows 重试替换时也要检查。
        const auto can_replace = [&request, &out] {
            if (!request.recheck_before_replace) return true;
            auto latest = sha256_file_hex(path_from_utf8(request.path));
            if (latest == out.revision) return true;
            out.revision = std::move(latest);
            return false;
        };
        const auto ec = ooxml::write_document_file(request.path, prepared.bytes,
                                                   ooxml::DocumentFileMode::Replace, can_replace);
        if (ec) {
            out.status = ec == std::errc::operation_canceled && !out.revision.empty()
                ? DocumentUpdate::Status::Conflict : DocumentUpdate::Status::Busy;
            return out;
        }
        out.written = true;
        out.revision = sha256_hex(prepared.bytes);
    }
    out.status = DocumentUpdate::Status::Saved;
    return out;
}

DocumentUpdate create_document_file(const std::string& path, const std::string& bytes, const std::function<void()>& before_write) {
    const auto guard = MtimeTracker::instance().acquire_write_guard(path);
    DocumentUpdate out;
    std::error_code ec;
    if (std::filesystem::exists(path_from_utf8(path), ec)) {
        out.status = DocumentUpdate::Status::Conflict;
        return out;
    }
    if (bytes.empty()) return out;
    if (before_write) before_write();
    const auto parent = path_from_utf8(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    if (ec) return out;
    ec = ooxml::write_document_file(path, bytes, ooxml::DocumentFileMode::Create);
    if (ec) {
        if (ec == std::errc::file_exists) out.status = DocumentUpdate::Status::Conflict;
        return out;
    }
    out.status = DocumentUpdate::Status::Saved;
    out.written = true;
    out.revision = sha256_hex(bytes);
    return out;
}

} // namespace acecode

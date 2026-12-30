#include "document_path.hpp"

#include "ooxml/document_file.hpp"
#include "tool_errors.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>

namespace acecode {

namespace fs = std::filesystem;

ResolvedDocumentPath resolve_document_path(const std::string& given, const ToolContext& ctx) {
    const auto alias = ctx.resolve_scratch_path_alias(given);
    if (!alias.success) return {{}, alias.error};
    auto path = path_from_utf8(alias.path);
    if (path.is_relative() && !ctx.cwd.empty()) path = path_from_utf8(ctx.cwd) / path;
    return {path_to_utf8(path.lexically_normal()), {}};
}

ResolvedDocumentPath resolve_document_file(const std::string& given, const ToolContext& ctx) {
    auto resolved = resolve_document_path(given, ctx);
    if (!resolved.error.empty()) return resolved;
    const auto path = path_from_utf8(resolved.path);
    std::error_code ec;
    if (!ooxml::settled([&path, &ec] { return fs::exists(path, ec); })) return {{}, ToolErrors::file_not_found(resolved.path, ctx.cwd)};
    if (!fs::is_regular_file(path, ec)) return {{}, ToolErrors::path_not_regular_file(resolved.path)};
    return resolved;
}

bool document_larger_than(const std::string& path, std::uintmax_t limit) {
    std::error_code ec;
    const auto size = fs::file_size(path_from_utf8(path), ec);
    return !ec && size > limit;
}

void save_document_checkpoint(const ToolContext& ctx, const std::string& path) {
    if (!ctx.track_file_write_before) return;
    try {
        ctx.track_file_write_before(path);
    } catch (const std::exception& e) {
        LOG_WARN(std::string("[documents] checkpoint hook failed: ") + e.what());
    }
}

} // namespace acecode

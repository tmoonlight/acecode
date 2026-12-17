#include "web/home_appearance_store.hpp"

#include "utils/atomic_file.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <fstream>
#include <system_error>
#include <vector>

namespace acecode::web {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kVersionLength = 16;

struct FormatInfo {
    const char* mime;
    const char* ext;
};

constexpr FormatInfo kFormats[] = {
    {"image/png", "png"},
    {"image/jpeg", "jpg"},
    {"image/gif", "gif"},
    {"image/webp", "webp"},
};

const char* mime_for_ext(const std::string& ext) {
    for (const auto& format : kFormats) {
        if (ext == format.ext) return format.mime;
    }
    return nullptr;
}

const char* ext_for_mime(const std::string& mime) {
    for (const auto& format : kFormats) {
        if (mime == format.mime) return format.ext;
    }
    return nullptr;
}

bool is_hex_version(const std::string& value) {
    if (value.size() != kVersionLength) return false;
    for (const char c : value) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

// 拆 `<kind>-<16 位十六进制>.<ext>`;其它名字(含写到一半的 .tmp)一律不认。
bool parse_file_name(const std::string& name, const std::string& kind,
                     std::string& version, std::string& mime) {
    const std::string prefix = kind + "-";
    if (name.rfind(prefix, 0) != 0) return false;
    const auto dot = name.find('.', prefix.size());
    if (dot == std::string::npos) return false;
    version = name.substr(prefix.size(), dot - prefix.size());
    const char* found = mime_for_ext(name.substr(dot + 1));
    if (!found || !is_hex_version(version)) return false;
    mime = found;
    return true;
}

} // namespace

HomeAppearanceStore::HomeAppearanceStore(fs::path root) : root_(std::move(root)) {}

bool HomeAppearanceStore::known_kind(const std::string& kind) {
    return kind == "background" || kind == "icon";
}

std::size_t HomeAppearanceStore::max_bytes(const std::string& kind) {
    if (kind == "background") return 16u * 1024u * 1024u;
    if (kind == "icon") return 4u * 1024u * 1024u;
    return 0;
}

std::optional<std::string> HomeAppearanceStore::sniff_mime(const std::string& bytes) {
    const auto starts = [&bytes](const char* magic, std::size_t length, std::size_t offset = 0) {
        return bytes.size() >= offset + length && bytes.compare(offset, length, magic, length) == 0;
    };
    if (starts("\x89PNG\r\n\x1a\n", 8)) return std::string("image/png");
    if (starts("\xFF\xD8\xFF", 3)) return std::string("image/jpeg");
    if (starts("GIF87a", 6) || starts("GIF89a", 6)) return std::string("image/gif");
    if (starts("RIFF", 4) && starts("WEBP", 4, 8)) return std::string("image/webp");
    return std::nullopt;
}

std::optional<HomeAppearanceStore::Current>
HomeAppearanceStore::current_locked(const std::string& kind) const {
    std::error_code ec;
    if (!fs::is_directory(root_, ec)) return std::nullopt;
    std::optional<Current> best;
    fs::file_time_type best_time{};
    for (fs::directory_iterator it(root_, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry_ec;
        if (!it->is_regular_file(entry_ec)) continue;
        std::string version, mime;
        if (!parse_file_name(path_to_utf8(it->path().filename()), kind, version, mime)) continue;
        const auto time = it->last_write_time(entry_ec);
        // 两个 daemon 同时换图时可能短暂留下两份,取最新写入的那份。
        if (!best || time > best_time) {
            best = Current{it->path(), version, mime};
            best_time = time;
        }
    }
    return best;
}

nlohmann::json HomeAppearanceStore::state() const {
    std::lock_guard<std::mutex> lock(mu_);
    nlohmann::json result = nlohmann::json::object();
    for (const char* kind : {"background", "icon"}) {
        const auto current = current_locked(kind);
        result[kind] = current
            ? nlohmann::json{{"version", current->version}, {"type", current->mime}}
            : nlohmann::json(nullptr);
    }
    return result;
}

std::optional<HomeAppearanceImage> HomeAppearanceStore::read(const std::string& kind) const {
    if (!known_kind(kind)) return std::nullopt;
    std::lock_guard<std::mutex> lock(mu_);
    const auto current = current_locked(kind);
    if (!current) return std::nullopt;
    std::error_code ec;
    const auto size = fs::file_size(current->path, ec);
    if (ec || size == 0 || size > max_bytes(kind)) return std::nullopt;
    std::ifstream input(current->path, std::ios::binary);
    if (!input) return std::nullopt;
    std::string bytes(static_cast<std::size_t>(size), '\0');
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (input.gcount() != static_cast<std::streamsize>(bytes.size())) return std::nullopt;
    // 文件在磁盘上可能被别的程序换过,按内容重新认一次,对不上就当没有。
    if (sniff_mime(bytes) != current->mime) return std::nullopt;
    return HomeAppearanceImage{std::move(bytes), current->mime, current->version};
}

HomeAppearanceSaveError HomeAppearanceStore::save(const std::string& kind, const std::string& bytes) {
    if (!known_kind(kind)) return HomeAppearanceSaveError::UnknownKind;
    if (bytes.empty() || bytes.size() > max_bytes(kind)) return HomeAppearanceSaveError::TooLarge;
    const auto mime = sniff_mime(bytes);
    if (!mime) return HomeAppearanceSaveError::UnsupportedFormat;

    const std::string version = sha256_hex(bytes).substr(0, kVersionLength);
    const std::string name = kind + "-" + version + "." + ext_for_mime(*mime);
    std::lock_guard<std::mutex> lock(mu_);
    if (!atomic_write_file(path_to_utf8(root_ / path_from_utf8(name)), bytes)) {
        return HomeAppearanceSaveError::WriteFailed;
    }
    // 新图落盘后再清旧图:中途失败时最多多留一份,不会两份都没有。
    std::error_code ec;
    std::vector<fs::path> stale;
    for (fs::directory_iterator it(root_, ec), end; !ec && it != end; it.increment(ec)) {
        std::string other_version, other_mime;
        const auto file_name = path_to_utf8(it->path().filename());
        if (file_name != name && parse_file_name(file_name, kind, other_version, other_mime)) {
            stale.push_back(it->path());
        }
    }
    for (const auto& path : stale) {
        std::error_code remove_ec;
        fs::remove(path, remove_ec);
    }
    return HomeAppearanceSaveError::None;
}

bool HomeAppearanceStore::remove(const std::string& kind) {
    if (!known_kind(kind)) return false;
    std::lock_guard<std::mutex> lock(mu_);
    std::error_code ec;
    if (!fs::is_directory(root_, ec)) return true;
    std::vector<fs::path> matches;
    for (fs::directory_iterator it(root_, ec), end; !ec && it != end; it.increment(ec)) {
        std::string version, mime;
        if (parse_file_name(path_to_utf8(it->path().filename()), kind, version, mime)) {
            matches.push_back(it->path());
        }
    }
    bool ok = !ec;
    for (const auto& path : matches) {
        std::error_code remove_ec;
        fs::remove(path, remove_ec);
        if (remove_ec) ok = false;
    }
    return ok;
}

} // namespace acecode::web

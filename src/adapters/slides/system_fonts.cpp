#include "system_fonts.hpp"

#include "utils/utf8_path.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <set>

namespace acecode::slides {
namespace {

namespace fs = std::filesystem;

constexpr std::uint64_t kMaxFontBytes = 256ull * 1024 * 1024;

struct Table {
    std::string tag;
    std::uint32_t checksum = 0;
    std::uint32_t offset = 0;
    std::uint32_t length = 0;
};

std::uint16_t be16(const std::string& b, std::size_t at) {
    return static_cast<std::uint16_t>((static_cast<unsigned char>(b[at]) << 8) | static_cast<unsigned char>(b[at + 1]));
}

std::uint32_t be32(const std::string& b, std::size_t at) {
    return (static_cast<std::uint32_t>(be16(b, at)) << 16) | be16(b, at + 2);
}

void put16(std::string& b, std::size_t at, std::uint32_t v) {
    b[at] = static_cast<char>((v >> 8) & 0xFF);
    b[at + 1] = static_cast<char>(v & 0xFF);
}

void put32(std::string& b, std::size_t at, std::uint32_t v) {
    put16(b, at, v >> 16);
    put16(b, at + 2, v & 0xFFFF);
}

// 一次只读需要的几段,建索引时不用把上百兆字体全读进来。
class FontReader {
public:
    explicit FontReader(const fs::path& path) : in_(path, std::ios::binary) {}
    std::string at(std::uint64_t offset, std::size_t length) {
        std::string out(length, '\0');
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(offset));
        in_.read(out.data(), static_cast<std::streamsize>(length));
        if (in_.gcount() != static_cast<std::streamsize>(length)) return {};
        return out;
    }

private:
    std::ifstream in_;
};

std::string utf16be_to_utf8(const std::string& raw) {
    std::string out;
    for (std::size_t i = 0; i + 1 < raw.size(); i += 2) {
        std::uint32_t cp = be16(raw, i);
        if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < raw.size()) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (be16(raw, i + 2) - 0xDC00u);
            i += 2;
        }
        if (cp < 0x80) out += static_cast<char>(cp);
        else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | ((cp >> 18) & 0x07));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    return out;
}

ParsedFontNames decode_names(const std::string& name, const std::string& os2) {
    ParsedFontNames out;
    if (name.size() < 6) return out;
    const std::size_t count = be16(name, 2);
    const std::size_t strings = be16(name, 4);
    std::set<std::string> families;
    for (std::size_t i = 0; i < count; ++i) {
        const auto p = 6 + i * 12;
        if (p + 12 > name.size()) break;
        const auto platform = be16(name, p);
        const auto language = be16(name, p + 4);
        const auto id = be16(name, p + 6);
        const std::size_t length = be16(name, p + 8);
        const std::size_t at = strings + be16(name, p + 10);
        if ((id != 1 && id != 4 && id != 6 && id != 16) || at + length > name.size()) continue;
        const auto raw = name.substr(at, length);
        std::string text;
        if (platform == 3 || platform == 0) text = utf16be_to_utf8(raw);
        else if (platform == 1 && std::all_of(raw.begin(), raw.end(), [](char c) { return c >= 0x20 && c < 0x7F; })) text = raw;
        if (text.empty()) continue;
        if (id == 1 || id == 16) families.insert(text);
        // local() 认英文全名;没有英文名的字体就用先遇到的那个。
        else if (id == 4 && (out.full_name.empty() || (platform == 3 && language == 0x409))) out.full_name = text;
        else if (id == 6 && out.postscript_name.empty()) out.postscript_name = text;
    }
    out.families.assign(families.begin(), families.end());
    if (os2.size() >= 64) {
        const auto selection = be16(os2, 62);
        out.italic = (selection & 0x01) != 0;
        out.bold = (selection & 0x20) != 0;
    }
    return out;
}

std::string lower_ascii(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

std::string index_key(const std::string& family, bool bold, bool italic) {
    return lower_ascii(family) + (bold ? "|b" : "|") + (italic ? "i" : "");
}

fs::path environment_path(const char* name) {
#ifdef _WIN32
    const std::wstring wide(name, name + std::char_traits<char>::length(name));
    const wchar_t* value = _wgetenv(wide.c_str());
    return value ? fs::path(value) : fs::path();
#else
    const char* value = std::getenv(name);
    return value ? fs::path(value) : fs::path();
#endif
}

struct FontDirectory {
    fs::path path;
    bool installed = true;
};

std::vector<FontDirectory> font_directories() {
    std::vector<FontDirectory> out;
    const auto add = [&out](const fs::path& base, const char* rest, bool installed = true) {
        if (!base.empty()) out.push_back({base / path_from_utf8(rest), installed});
    };
#ifdef _WIN32
    add(environment_path("WINDIR"), "Fonts");
    add(environment_path("LOCALAPPDATA"), "Microsoft/Windows/Fonts");
    // Office 按需下载的云字体(Aptos 等)只放在这里,没有装进系统。
    add(environment_path("LOCALAPPDATA"), "Microsoft/FontCache/4/CloudFonts", false);
#elif defined(__APPLE__)
    out.push_back({"/System/Library/Fonts", true});
    out.push_back({"/Library/Fonts", true});
    add(environment_path("HOME"), "Library/Fonts");
    out.push_back({"/System/Library/AssetsV2/com_apple_MobileAsset_Font7", true});
    out.push_back({"/System/Library/AssetsV2/com_apple_MobileAsset_Font8", true});
    out.push_back({"/Applications/Microsoft PowerPoint.app/Contents/Resources/DFonts", false});
    add(environment_path("HOME"), "Library/Group Containers/UBF8T346G9.Office/FontCache/4/CloudFonts", false);
#else
    out.push_back({"/usr/share/fonts", true});
    out.push_back({"/usr/local/share/fonts", true});
    add(environment_path("HOME"), ".fonts");
    add(environment_path("HOME"), ".local/share/fonts");
#endif
    return out;
}

void index_file(const fs::path& file, bool installed, std::map<std::string, FontFaceInfo>& index) {
    FontReader reader(file);
    const auto head = reader.at(0, 12);
    if (head.empty()) return;
    std::vector<std::uint32_t> offsets{0};
    if (head.compare(0, 4, "ttcf") == 0) {
        const auto count = (std::min)(be32(head, 8), 64u);
        const auto table = reader.at(12, count * 4);
        if (table.empty()) return;
        offsets.clear();
        for (std::uint32_t i = 0; i < count; ++i) offsets.push_back(be32(table, i * 4));
    }
    for (std::size_t face = 0; face < offsets.size(); ++face) {
        const auto start = reader.at(offsets[face], 12);
        if (start.empty()) return;
        const std::size_t tables = be16(start, 4);
        const auto directory = reader.at(static_cast<std::uint64_t>(offsets[face]) + 12, tables * 16);
        if (directory.empty()) return;
        std::string name;
        std::string os2;
        for (std::size_t i = 0; i < tables; ++i) {
            const auto tag = directory.substr(i * 16, 4);
            const auto offset = be32(directory, i * 16 + 8);
            const auto length = be32(directory, i * 16 + 12);
            if (length > 4u * 1024 * 1024) continue;
            if (tag == "name") name = reader.at(offset, length);
            else if (tag == "OS/2") os2 = reader.at(offset, length);
        }
        const auto names = decode_names(name, os2);
        for (const auto& family : names.families) {
            // 先扫到的目录优先;装在系统里的排在云字体前面。
            index.try_emplace(index_key(family, names.bold, names.italic),
                FontFaceInfo{names.full_name, names.postscript_name, installed, file, static_cast<int>(face)});
        }
    }
}

std::map<std::string, FontFaceInfo> build_index() {
    std::map<std::string, FontFaceInfo> index;
    for (const auto& directory : font_directories()) {
        std::error_code ec;
        fs::recursive_directory_iterator it(directory.path, fs::directory_options::skip_permission_denied, ec);
        for (const auto end = fs::recursive_directory_iterator(); !ec && it != end; it.increment(ec)) {
            std::error_code ignored;
            if (!it->is_regular_file(ignored) || ignored) continue;
            const auto extension = lower_ascii(path_to_utf8(it->path().extension()));
            if (extension != ".ttf" && extension != ".otf" && extension != ".ttc" && extension != ".otc") continue;
            index_file(it->path(), directory.installed, index);
        }
    }
    return index;
}

struct FontIndex {
    std::mutex mu;
    bool ready = false;
    std::chrono::steady_clock::time_point built_at;
    std::map<std::string, FontFaceInfo> faces;
};

FontIndex& font_index() {
    static FontIndex instance;
    return instance;
}

// 排版用不到的表:轮廓、提示指令、位图字形、竖排字宽、签名。
bool is_drawing_table(const std::string& tag) {
    static const std::set<std::string> kTables{
        "glyf", "loca", "CFF ", "CFF2", "gvar", "cvt ", "cvar", "fpgm", "prep", "EBDT", "EBLC", "EBSC",
        "CBDT", "CBLC", "sbix", "SVG ", "DSIG", "hdmx", "VDMX", "LTSH", "JSTF", "gasp", "vmtx", "vhea",
        "VORG", "meta", "PCLT"};
    return kTables.count(tag) != 0;
}

std::optional<std::string> read_file(const fs::path& path) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec || size < 12 || size > kMaxFontBytes) return std::nullopt;
    std::ifstream in(path, std::ios::binary);
    std::string out(static_cast<std::size_t>(size), '\0');
    in.read(out.data(), static_cast<std::streamsize>(size));
    if (in.gcount() != static_cast<std::streamsize>(size)) return std::nullopt;
    return out;
}

} // namespace

std::optional<FontFaceInfo> find_system_font(const FontFaceRequest& request) {
    auto& index = font_index();
    std::lock_guard<std::mutex> lock(index.mu);
    const auto key = index_key(request.family, request.bold, request.italic);
    const auto now = std::chrono::steady_clock::now();
    if (!index.ready) {
        index.faces = build_index();
        index.ready = true;
        index.built_at = now;
    }
    auto found = index.faces.find(key);
    // 没找到可能是刚装的字体;最多每分钟重扫一次。
    if (found == index.faces.end() && now - index.built_at > std::chrono::minutes(1)) {
        index.faces = build_index();
        index.built_at = now;
        found = index.faces.find(key);
    }
    if (found == index.faces.end()) return std::nullopt;
    return found->second;
}

std::optional<std::string> extract_font_face(const std::string& bytes, int face_index, bool metrics_only) {
    if (bytes.size() < 12 || face_index < 0) return std::nullopt;
    std::size_t base = 0;
    if (bytes.compare(0, 4, "ttcf") == 0) {
        const auto slot = 12 + static_cast<std::size_t>(face_index) * 4;
        if (static_cast<std::uint32_t>(face_index) >= be32(bytes, 8) || slot + 4 > bytes.size()) return std::nullopt;
        base = be32(bytes, slot);
    } else if (face_index != 0) {
        return std::nullopt;
    } else if (!metrics_only) {
        return bytes;
    }
    if (base + 12 > bytes.size()) return std::nullopt;
    const std::size_t count = be16(bytes, base + 4);
    if (base + 12 + count * 16 > bytes.size()) return std::nullopt;
    std::vector<Table> tables;
    for (std::size_t i = 0; i < count; ++i) {
        const auto p = base + 12 + i * 16;
        Table table{bytes.substr(p, 4), be32(bytes, p + 4), be32(bytes, p + 8), be32(bytes, p + 12)};
        if (static_cast<std::uint64_t>(table.offset) + table.length > bytes.size()) return std::nullopt;
        if (metrics_only && is_drawing_table(table.tag)) continue;
        tables.push_back(std::move(table));
    }
    if (tables.empty()) return std::nullopt;
    std::uint32_t power = 1;
    std::uint32_t log = 0;
    while (power * 2 <= tables.size()) {
        power *= 2;
        ++log;
    }
    std::string out(12 + tables.size() * 16, '\0');
    std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(base), 4, out.begin());
    put16(out, 4, static_cast<std::uint32_t>(tables.size()));
    put16(out, 6, power * 16);
    put16(out, 8, log);
    put16(out, 10, static_cast<std::uint32_t>(tables.size()) * 16 - power * 16);
    for (std::size_t i = 0; i < tables.size(); ++i) {
        const auto p = 12 + i * 16;
        const auto& table = tables[i];
        out.replace(p, 4, table.tag);
        put32(out, p + 4, table.checksum);
        put32(out, p + 8, static_cast<std::uint32_t>(out.size()));
        put32(out, p + 12, table.length);
        out.append(bytes, table.offset, table.length);
        while (out.size() % 4) out += '\0';
    }
    return out;
}

std::optional<ParsedFontNames> parse_font_names(const std::string& bytes) {
    if (bytes.size() < 12) return std::nullopt;
    const std::size_t count = be16(bytes, 4);
    if (12 + count * 16 > bytes.size()) return std::nullopt;
    std::string name;
    std::string os2;
    for (std::size_t i = 0; i < count; ++i) {
        const auto p = 12 + i * 16;
        const auto offset = be32(bytes, p + 8);
        const auto length = be32(bytes, p + 12);
        if (static_cast<std::uint64_t>(offset) + length > bytes.size()) return std::nullopt;
        if (bytes.compare(p, 4, "name") == 0) name = bytes.substr(offset, length);
        else if (bytes.compare(p, 4, "OS/2") == 0) os2 = bytes.substr(offset, length);
    }
    if (name.empty()) return std::nullopt;
    return decode_names(name, os2);
}

std::optional<std::string> read_font_file(const FontFaceInfo& face) {
    const auto bytes = read_file(face.file);
    return bytes ? extract_font_face(*bytes, face.face_index, false) : std::nullopt;
}

std::optional<std::string> read_font_metrics(const FontFaceInfo& face) {
    const auto bytes = read_file(face.file);
    return bytes ? extract_font_face(*bytes, face.face_index, true) : std::nullopt;
}

} // namespace acecode::slides

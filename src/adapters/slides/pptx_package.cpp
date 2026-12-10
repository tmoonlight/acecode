#include "pptx_package.hpp"

#include <algorithm>
#include <cstdint>
#include <set>
#include <zip.h>

namespace acecode::slides {
namespace {

constexpr zip_int64_t kMaxEntries = 20000;
constexpr std::uint64_t kMaxUncompressedBytes = 1024ull * 1024 * 1024;

struct ZipDiscard {
    void operator()(zip_t* archive) const { if (archive) zip_discard(archive); }
};
using ZipHandle = std::unique_ptr<zip_t, ZipDiscard>;

struct ZipFileClose {
    void operator()(zip_file_t* file) const { if (file) zip_fclose(file); }
};

void note_error(std::string* error, std::string message) {
    if (error) *error = std::move(message);
}

// 从内存打开。zip_open_from_source 成功后接管 source。
ZipHandle open_memory(const std::string& bytes, int flags) {
    zip_error_t failure;
    zip_error_init(&failure);
    zip_source_t* source = zip_source_buffer_create(bytes.data(), bytes.size(), 0, &failure);
    if (!source) {
        zip_error_fini(&failure);
        return {};
    }
    zip_t* archive = zip_open_from_source(source, flags, &failure);
    if (!archive) zip_source_free(source);
    zip_error_fini(&failure);
    return ZipHandle(archive);
}

// 把写好的内存 source 整份读出来。
std::optional<std::string> read_source(zip_source_t* source) {
    zip_stat_t info;
    zip_stat_init(&info);
    if (zip_source_stat(source, &info) != 0 || !(info.valid & ZIP_STAT_SIZE) || zip_source_open(source) != 0) return std::nullopt;
    std::string out(static_cast<std::size_t>(info.size), '\0');
    std::size_t at = 0;
    while (at < out.size()) {
        const auto n = zip_source_read(source, out.data() + at, out.size() - at);
        if (n <= 0) break;
        at += static_cast<std::size_t>(n);
    }
    zip_source_close(source);
    if (at != out.size()) return std::nullopt;
    return out;
}

std::string directory_of(const std::string& part) {
    const auto slash = part.rfind('/');
    return slash == std::string::npos ? std::string{} : part.substr(0, slash);
}

std::vector<std::string> split_path(std::string_view path) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at <= path.size()) {
        const auto slash = path.find('/', at);
        const auto piece = path.substr(at, slash == std::string_view::npos ? path.size() - at : slash - at);
        if (!piece.empty()) out.emplace_back(piece);
        if (slash == std::string_view::npos) break;
        at = slash + 1;
    }
    return out;
}

std::string percent_decode(std::string_view text) {
    const auto digit = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
            : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    };
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && digit(text[i + 1]) >= 0 && digit(text[i + 2]) >= 0) {
            out += static_cast<char>(digit(text[i + 1]) * 16 + digit(text[i + 2]));
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}

} // namespace

std::string make_package(const std::vector<std::pair<std::string, std::string>>& parts) {
    zip_error_t failure;
    zip_error_init(&failure);
    zip_source_t* source = zip_source_buffer_create(nullptr, 0, 0, &failure);
    if (!source) return {};
    zip_source_keep(source);
    zip_t* archive = zip_open_from_source(source, ZIP_TRUNCATE, &failure);
    zip_error_fini(&failure);
    if (!archive) {
        zip_source_free(source);
        zip_source_free(source);
        return {};
    }
    bool ok = true;
    for (const auto& [name, content] : parts) {
        auto* entry = zip_source_buffer(archive, content.data(), content.size(), 0);
        const auto index = entry ? zip_file_add(archive, name.c_str(), entry, ZIP_FL_ENC_UTF_8) : -1;
        if (index < 0) {
            if (entry) zip_source_free(entry);
            ok = false;
            break;
        }
        // 固定时间:同样的内容拼出来逐字节相同。
        zip_file_set_dostime(archive, static_cast<zip_uint64_t>(index), 0, (1 << 5) | 1, 0);
    }
    if (!ok || zip_close(archive) != 0) {
        zip_discard(archive);
        zip_source_free(source);
        return {};
    }
    auto out = read_source(source);
    zip_source_free(source);
    return out.value_or(std::string{});
}

std::string relationships_part(const std::string& part) {
    const auto slash = part.rfind('/');
    if (slash == std::string::npos) return "_rels/" + part + ".rels";
    return part.substr(0, slash) + "/_rels/" + part.substr(slash + 1) + ".rels";
}

std::string resolve_target(const std::string& part, std::string_view target) {
    const auto cut = target.find_first_of("?#");
    if (cut != std::string_view::npos) target = target.substr(0, cut);
    const std::string decoded = percent_decode(target);
    std::vector<std::string> out;
    if (decoded.empty()) return {};
    if (decoded.front() != '/') out = split_path(directory_of(part));
    for (auto& piece : split_path(decoded)) {
        if (piece == ".") continue;
        if (piece == "..") {
            if (out.empty()) return {};
            out.pop_back();
            continue;
        }
        out.push_back(std::move(piece));
    }
    std::string joined;
    for (const auto& piece : out) joined += (joined.empty() ? "" : "/") + piece;
    return joined;
}

std::string relative_target(const std::string& part, const std::string& to) {
    const auto from = split_path(directory_of(part));
    const auto dest = split_path(to);
    std::size_t same = 0;
    while (same < from.size() && same + 1 < dest.size() && from[same] == dest[same]) ++same;
    std::string out;
    for (std::size_t i = same; i < from.size(); ++i) out += "../";
    for (std::size_t i = same; i < dest.size(); ++i) out += (i > same ? "/" : "") + dest[i];
    return out;
}

std::unique_ptr<PptxPackage> PptxPackage::open_archive(std::string bytes, std::string* error) {
    auto package = std::make_unique<PptxPackage>(OpenKey{});
    package->source_ = std::move(bytes);
    const auto archive = open_memory(package->source_, ZIP_RDONLY | ZIP_CHECKCONS);
    if (!archive) {
        // 加密的 PPT 不是 zip,而是 OLE 复合文档。
        const bool ole = package->source_.rfind("\xD0\xCF\x11\xE0", 0) == 0;
        note_error(error, ole ? "encrypted or legacy file" : "not a valid pptx package");
        return nullptr;
    }
    const auto count = zip_get_num_entries(archive.get(), 0);
    if (count <= 0 || count > kMaxEntries) {
        note_error(error, "unexpected number of package parts");
        return nullptr;
    }
    std::uint64_t total = 0;
    for (zip_int64_t i = 0; i < count; ++i) {
        zip_stat_t info;
        if (zip_stat_index(archive.get(), static_cast<zip_uint64_t>(i), 0, &info) != 0 ||
            !(info.valid & ZIP_STAT_NAME) || !(info.valid & ZIP_STAT_SIZE)) {
            note_error(error, "unreadable package entry");
            return nullptr;
        }
        const std::string name = info.name;
        if (name.empty() || name.back() == '/') continue;
        if ((info.valid & ZIP_STAT_ENCRYPTION_METHOD) && info.encryption_method != ZIP_EM_NONE) {
            note_error(error, "encrypted or legacy file");
            return nullptr;
        }
        total += info.size;
        if (total > kMaxUncompressedBytes) {
            note_error(error, "package is too large");
            return nullptr;
        }
        if (!package->sizes_.emplace(name, static_cast<std::size_t>(info.size)).second) {
            note_error(error, "duplicate package part: " + name);
            return nullptr;
        }
        package->order_.push_back(name);
    }
    return package;
}

std::unique_ptr<PptxPackage> PptxPackage::open(std::string bytes, std::string* error) {
    auto package = open_archive(std::move(bytes), error);
    if (package && (!package->has("[Content_Types].xml") || package->presentation_part().empty())) {
        note_error(error, "not a presentation");
        return nullptr;
    }
    return package;
}

bool PptxPackage::has(const std::string& part) const {
    if (written_.count(part)) return true;
    return sizes_.count(part) && !removed_.count(part);
}

std::vector<std::string> PptxPackage::parts() const {
    std::vector<std::string> out;
    for (const auto& name : order_) {
        if (!removed_.count(name)) out.push_back(name);
    }
    for (const auto& [name, content] : written_) {
        (void)content;
        if (!sizes_.count(name)) out.push_back(name);
    }
    return out;
}

std::optional<std::string> PptxPackage::read(const std::string& part) const {
    if (const auto written = written_.find(part); written != written_.end()) return written->second;
    if (!has(part)) return std::nullopt;
    if (const auto cached = cache_.find(part); cached != cache_.end()) return cached->second;
    if (!reader_) {
        auto archive = open_memory(source_, ZIP_RDONLY);
        if (!archive) return std::nullopt;
        reader_ = std::shared_ptr<void>(archive.release(),
            [](void* raw) { zip_discard(static_cast<zip_t*>(raw)); });
    }
    std::unique_ptr<zip_file_t, ZipFileClose> file(
        zip_fopen(static_cast<zip_t*>(reader_.get()), part.c_str(), 0));
    if (!file) return std::nullopt;
    std::string out(sizes_.at(part), '\0');
    std::size_t at = 0;
    while (at < out.size()) {
        const auto n = zip_fread(file.get(), out.data() + at, out.size() - at);
        if (n <= 0) return std::nullopt;
        at += static_cast<std::size_t>(n);
    }
    // 只缓存 XML;图片和视频用一次就够,留着只会占内存。
    if (part.size() > 4 && (part.compare(part.size() - 4, 4, ".xml") == 0 ||
                            part.compare(part.size() - 5, 5, ".rels") == 0)) {
        cache_[part] = out;
    }
    return out;
}

void PptxPackage::write(const std::string& part, std::string content) {
    if (const auto current = read(part); current && *current == content) return;
    removed_.erase(part);
    cache_.erase(part);
    written_[part] = std::move(content);
}

void PptxPackage::remove(const std::string& part) {
    written_.erase(part);
    cache_.erase(part);
    if (sizes_.count(part)) removed_[part] = true;
}

std::optional<std::string> PptxPackage::save(std::string* error) const {
    if (!changed()) return source_;
    zip_error_t failure;
    zip_error_init(&failure);
    // 写回到同一个内存 source。给它一份拷贝,source_ 保持打开时的内容。
    zip_source_t* source = zip_source_buffer_create(nullptr, 0, 0, &failure);
    const auto fail = [&error, &failure, &source](const char* message) -> std::optional<std::string> {
        note_error(error, message);
        zip_error_fini(&failure);
        if (source) zip_source_free(source);
        return std::nullopt;
    };
    if (!source) return fail("cannot create package");
    if (zip_source_begin_write(source) != 0 ||
        zip_source_write(source, source_.data(), source_.size()) != static_cast<zip_int64_t>(source_.size()) ||
        zip_source_commit_write(source) != 0) {
        return fail("cannot prepare package");
    }
    zip_source_keep(source); // archive 关闭后还要从它读结果
    zip_t* archive = zip_open_from_source(source, 0, &failure);
    if (!archive) {
        zip_source_free(source);
        return fail("cannot reopen package");
    }
    bool ok = true;
    for (const auto& [name, unused] : removed_) {
        (void)unused;
        const auto index = zip_name_locate(archive, name.c_str(), 0);
        ok = ok && index >= 0 && zip_delete(archive, static_cast<zip_uint64_t>(index)) == 0;
    }
    for (const auto& [name, content] : written_) {
        auto* entry = zip_source_buffer(archive, content.data(), content.size(), 0);
        if (!entry) {
            ok = false;
            break;
        }
        const auto index = zip_name_locate(archive, name.c_str(), 0);
        const auto added = index >= 0
            ? (zip_file_replace(archive, static_cast<zip_uint64_t>(index), entry, ZIP_FL_ENC_UTF_8) == 0 ? index : -1)
            : zip_file_add(archive, name.c_str(), entry, ZIP_FL_ENC_UTF_8);
        if (added < 0) {
            zip_source_free(entry);
            ok = false;
            break;
        }
    }
    if (!ok || zip_close(archive) != 0) {
        zip_discard(archive);
        return fail("cannot write package");
    }
    auto out = read_source(source);
    if (!out) return fail("cannot read new package");
    zip_error_fini(&failure);
    zip_source_free(source);
    return out;
}

std::vector<Relationship> PptxPackage::relationships(const std::string& part) const {
    std::vector<Relationship> out;
    const auto raw = read(relationships_part(part));
    if (!raw) return out;
    const auto doc = XmlDocument::parse(*raw);
    if (!doc) return out;
    for (const int index : doc->children(doc->root(), "Relationship")) {
        const auto& node = doc->node(index);
        Relationship item;
        item.id = node.value("Id");
        item.type = node.value("Type");
        item.external = node.value("TargetMode") == "External";
        const auto target = node.value("Target");
        item.target = item.external ? target : resolve_target(part, target);
        out.push_back(std::move(item));
    }
    return out;
}

std::string PptxPackage::presentation_part() const {
    for (const auto& item : relationships("")) {
        if (item.external) continue;
        const std::string_view type = item.type;
        constexpr std::string_view kSuffix = "/officeDocument";
        if (type.size() >= kSuffix.size() && type.substr(type.size() - kSuffix.size()) == kSuffix &&
            has(item.target)) {
            const auto raw = read(item.target);
            const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
            if (doc && doc->node(doc->root()).local == "presentation") return item.target;
        }
    }
    return {};
}

std::vector<std::string> PptxPackage::slides() const {
    return listed(presentation_part(), "sldIdLst", "sldId");
}

std::vector<std::string> PptxPackage::listed(const std::string& part, std::string_view list, std::string_view item) const {
    std::vector<std::string> out;
    const auto raw = read(part);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return out;
    const auto links = relationships(part);
    for (const int index : doc->children(doc->child(doc->root(), list), item)) {
        std::string id;
        for (const auto& attribute : doc->node(index).attributes) {
            // r:id;前缀由文件自己定,所以按「带前缀、去前缀后叫 id」认。
            const auto colon = attribute.name.find(':');
            if (colon != std::string_view::npos && attribute.name.substr(colon + 1) == "id") {
                id = xml_unescape(attribute.raw_value);
            }
        }
        const auto link = std::find_if(links.begin(), links.end(),
            [&id](const Relationship& candidate) { return candidate.id == id; });
        out.push_back(link == links.end() ? std::string{} : link->target);
    }
    return out;
}

} // namespace acecode::slides

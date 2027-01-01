#include "media_shelf.hpp"
#include "image/image_processor.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"
#include <ace_mobile/channel.hpp>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <mutex>
#include <set>

namespace acecode::daemon {
namespace fs = std::filesystem;
using namespace ace::mobile;
namespace media_shelf {
namespace { constexpr uintmax_t limit = uintmax_t(1024) * 1024 * 1024; }

fs::path folder() { return path_from_utf8(get_acecode_dir()) / "mobile" / "media"; }

std::string identity(const std::string& path) {
    std::error_code ec;
    const auto file = path_from_utf8(path);
    const auto size = fs::file_size(file,ec);
    if (ec) return {};
    const auto written = fs::last_write_time(file,ec);
    if (ec) return {};
    return digest("v1\n" + path + "\n" + std::to_string(size) + "\n" +
                  std::to_string(static_cast<long long>(written.time_since_epoch().count()))).substr(0,32);
}

void touch(const fs::path& file) {
    std::error_code ec;
    fs::last_write_time(file,fs::file_time_type::clock::now(),ec);
}

void tidy() {
    struct Kept { fs::file_time_type used; uintmax_t size; fs::path path; };
    std::vector<Kept> kept;
    uintmax_t total = 0;
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    for (const auto& item : fs::directory_iterator(folder(),ec)) {
        Kept one{item.last_write_time(ec),item.file_size(ec),item.path()};
        if (ec) continue;
        if (one.path.extension() == ".part") {
            if (now - one.used > std::chrono::hours(1)) fs::remove(one.path,ec);
            continue;
        }
        total += one.size;
        kept.push_back(std::move(one));
    }
    std::sort(kept.begin(),kept.end(),[](const Kept& a, const Kept& b) { return a.used < b.used; });
    for (const auto& item : kept) {
        if (total <= limit) break;
        if (fs::remove(item.path,ec)) total -= item.size;
    }
}

std::vector<std::string> paths() {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& item : fs::directory_iterator(folder(),ec))
        if (item.path().extension() != ".part") out.push_back(path_to_utf8(item.path()));
    return out;
}
} // namespace media_shelf

namespace {
constexpr uintmax_t quick = 300 * 1024; // Here in a moment as it is.
constexpr uintmax_t largest = 64 * 1024 * 1024;

int word(std::string_view bytes, size_t at, bool little) {
    if (at + 2 > bytes.size()) return 0;
    const int a = static_cast<unsigned char>(bytes[at]), b = static_cast<unsigned char>(bytes[at+1]);
    return little ? a | b << 8 : a << 8 | b;
}
// Files that are best left as they are, so that they are not tried each time.
class Kept {
public:
    bool has(const std::string& key) {
        std::lock_guard<std::mutex> lock(mutex_);
        return keys_.count(key) != 0;
    }
    void add(const std::string& key) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (keys_.size() > 4096) keys_.clear();
        keys_.insert(key);
    }
private:
    std::mutex mutex_;
    std::set<std::string> keys_;
};
} // namespace

int photo_orientation(std::string_view jpeg) {
    if (word(jpeg,0,false) != 0xFFD8) return 1;
    for (size_t at = 2; at + 4 <= jpeg.size() && word(jpeg,at,false) >= 0xFFC0;) {
        const int mark = word(jpeg,at,false), size = word(jpeg,at + 2,false);
        if (mark == 0xFFDA || size < 2) break;
        const auto part = jpeg.substr(at + 4,static_cast<size_t>(size) - 2);
        at += 2 + static_cast<size_t>(size);
        if (mark != 0xFFE1 || part.substr(0,4) != "Exif" || part.size() < 14) continue;
        const auto notes = part.substr(6);
        const bool little = notes[0] == 'I';
        const auto table = static_cast<size_t>(word(notes,little ? 4 : 6,little));
        const int count = word(notes,table,little);
        for (int i = 0; i < count; ++i) {
            const auto entry = table + 2 + static_cast<size_t>(i) * 12;
            if (word(notes,entry,little) != 0x0112) continue;
            const int value = word(notes,entry + 8,little);
            return value >= 1 && value <= 8 ? value : 1;
        }
    }
    return 1;
}

std::string turned(std::string jpeg, int orientation) {
    if (orientation <= 1 || word(jpeg,0,false) != 0xFFD8) return jpeg;
    // One table with this one entry, the least an EXIF part can be.
    static constexpr char head[] = "\xFF\xE1\x00\x22" "Exif\0\0" "MM\0\x2A\0\0\0\x08" "\0\x01" "\x01\x12\0\x03\0\0\0\x01\0";
    std::string part(head,sizeof head - 1);
    part += static_cast<char>(orientation);
    part.append(6,'\0');
    return jpeg.insert(2,part);
}

Json smaller_picture(const std::string& path) {
    static Kept kept;
    const Json as_it_is = {{"original",true}};
    const auto key = media_shelf::identity(path);
    if (key.empty()) return {{"error","missing"}};
    const auto file = media_shelf::folder() / (key + "-view.jpg");
    std::error_code ec;
    if (fs::is_regular_file(file,ec)) {
        media_shelf::touch(file);
        return {{"path",path_to_utf8(file)}};
    }
    const auto size = fs::file_size(path_from_utf8(path),ec);
    if (ec || size <= quick || size > largest || kept.has(key)) return as_it_is;
    std::string bytes(static_cast<size_t>(size),'\0');
    std::ifstream in(path_from_utf8(path),std::ios::binary);
    if (!in.read(bytes.data(),static_cast<std::streamsize>(bytes.size()))) return {{"error","missing"}};
    image::ModelImageLimits limits;
    limits.max_bytes = quick;
    limits.max_side = 1600;
    limits.max_pixels = 1600 * 1600;
    limits.min_side = 1000;
    limits.jpeg_quality_steps = {84,76,68,60,50};
    const auto mime = image::image_mime_from_bytes(bytes);
    // What moves would stand still.
    auto made = mime == "image/gif" ? image::ModelImageCompression{} : image::compress_image_for_model(bytes,mime,false,limits);
    const int orientation = photo_orientation(bytes);
    const bool good = made.outcome == image::ModelImageOutcome::Compressed && made.bytes.size() < bytes.size() * 7 / 10 &&
        (orientation == 1 || made.mime_type == "image/jpeg");
    if (!good) {
        kept.add(key);
        return as_it_is;
    }
    const auto result = turned(std::move(made.bytes),orientation);
    fs::create_directories(file.parent_path(),ec);
    media_shelf::tidy();
    // Two phones may ask at once. Each writes its own, the last one stays.
    const auto part = file.parent_path() / (randomId() + ".part");
    std::ofstream out(part,std::ios::binary);
    out.write(result.data(),static_cast<std::streamsize>(result.size()));
    out.close();
    if (out) fs::rename(part,file,ec);
    if (!out || ec) {
        LOG_WARN("[mobile] picture not kept: " + path_to_utf8(file));
        fs::remove(part,ec);
        return as_it_is;
    }
    return {{"path",path_to_utf8(file)}};
}
} // namespace acecode::daemon

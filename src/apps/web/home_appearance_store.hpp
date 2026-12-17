#pragma once

// 设置 > 外观 > 首页的「背景」与「图标」两张用户图片。
//
// 图片是文件,不进 config.json:外观偏好每次保存都是整份快照、还会进桌面版启动注入,
// 放 base64 会把它们撑大。文件放在 config.json 旁的 home-appearance/ 里,各工作区的
// daemon 共用;文件名 `<kind>-<内容哈希前 16 位>.<扩展名>`,哈希即版本号,前端按它判断
// 换没换图。有这张图 = 自定义,没有 = 跟随主题。

#include <nlohmann/json.hpp>

#include <cstddef>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>

namespace acecode::web {

struct HomeAppearanceImage {
    std::string bytes;
    std::string mime;
    std::string version;
};

enum class HomeAppearanceSaveError {
    None,
    UnknownKind,
    TooLarge,
    UnsupportedFormat,
    WriteFailed,
};

class HomeAppearanceStore {
public:
    explicit HomeAppearanceStore(std::filesystem::path root);

    static bool known_kind(const std::string& kind);
    // 背景 16 MiB、图标 4 MiB;未知种类返回 0。
    static std::size_t max_bytes(const std::string& kind);
    // 只认 PNG / JPEG / GIF / WebP 的文件头,返回 MIME;其余(含 SVG)返回 nullopt。
    static std::optional<std::string> sniff_mime(const std::string& bytes);

    // {"background": {"version", "type"} | null, "icon": ...}
    nlohmann::json state() const;
    std::optional<HomeAppearanceImage> read(const std::string& kind) const;
    HomeAppearanceSaveError save(const std::string& kind, const std::string& bytes);
    // 删掉这一种的全部文件;本来就没有也算成功。
    bool remove(const std::string& kind);

private:
    struct Current {
        std::filesystem::path path;
        std::string version;
        std::string mime;
    };
    std::optional<Current> current_locked(const std::string& kind) const;

    std::filesystem::path root_;
    mutable std::mutex mu_;
};

} // namespace acecode::web

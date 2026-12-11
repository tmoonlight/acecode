#pragma once

// 读、改、存一份 .pptx 的唯一入口(docs/slides.md)。网页编辑器的保存和对话里的工具都走这里,
// 所以锁、版本比对、存盘前的修补和检查只有一套。

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace acecode {

constexpr std::uint64_t kMaxSlidesBytes = 200ull * 1024 * 1024;

bool is_slides_path(const std::string& path);

struct SlidesUpdate {
    enum class Status {
        Saved,      // 写好了,或内容没有变化
        IoError,    // 读不了
        Conflict,   // 磁盘上的内容不是 expected_revision
        Declined,   // change 自己放弃了,detail 是它给的原因
        Rejected,   // 改完的文件 PowerPoint 打不开,detail 是原因
        Busy,       // 换不上去,多半是 PowerPoint 正开着
    };
    Status status = Status::IoError;
    std::string revision;  // Saved:写好之后的版本;Conflict:磁盘上现在的版本
    std::string detail;
    bool written = false;
};

struct SlidesUpdateRequest {
    std::string path;
    std::string expected_revision;  // 空表示不比对
    // 从现有内容得到新内容;返回 nullopt 表示放弃,error 写原因。在文件锁里调用。
    std::function<std::optional<std::string>(const std::string& current, std::string& error)> change;
    std::function<void()> before_write;  // 换文件之前,用来存检查点
    bool tag_languages = false;          // 编辑器存的:引擎写的文字不带语言,改过的部件补上(slides::tag_text_languages)
};

SlidesUpdate update_slides_file(const SlidesUpdateRequest& request);

// 新建一份,内容是 bytes。已经有同名文件返回 Conflict,不覆盖。
SlidesUpdate create_slides_file(const std::string& path, const std::string& bytes, const std::function<void()>& before_write = {});

// 在文件锁里读整份内容。
std::optional<std::string> read_slides_file(const std::string& path);

} // namespace acecode

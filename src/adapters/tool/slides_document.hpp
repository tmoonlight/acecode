#pragma once

// 读、改、存一份 .pptx(docs/slides.md)。锁、版本比对和替换在 office_document,这里只给出 PPT 的修补和检查。

#include "office_document.hpp"

#include <functional>
#include <optional>
#include <string>

namespace acecode {

constexpr std::uint64_t kMaxSlidesBytes = kMaxOfficeBytes;

bool is_slides_path(const std::string& path);

using SlidesUpdate = DocumentUpdate;

struct SlidesUpdateRequest {
    std::string path;
    std::string expected_revision;  // 空表示不比对
    // 从现有内容得到新内容;返回 nullopt 表示放弃,error 写原因。在文件锁里调用。
    std::function<std::optional<std::string>(const std::string& current, std::string& error)> change;
    std::function<void()> before_write;  // 换文件之前,用来存检查点
    bool tag_languages = false;          // 编辑器存的:引擎写的文字不带语言,改过的部件补上(slides::tag_text_languages)
};

SlidesUpdate update_slides_file(const SlidesUpdateRequest& request);

} // namespace acecode

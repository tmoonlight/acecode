#pragma once

// 编辑器粘贴整页:来源是复制那一刻的整份 PPT(同一份、已经剪掉的、另一份都行)。规则对照 PowerPoint,见 docs/slides.md。

#include "pptx_package.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace acecode::slides {

struct SlidePaste {
    std::vector<std::size_t> pages;  // 来源里的哪几页(从 0 数),按给的顺序贴
    std::size_t at = 0;              // 贴在本份前几页的后面,0 是最前面
    bool keep_design = false;        // 保留源格式:连母版和主题一起搬来;否则用旁边那页(前一页,最前面时是第一页)的母版
    bool same_deck = false;          // 来源是本份更早的内容:跳到没有一起复制的页的链接还有意义
};

// 失败时 error 写原因(英文),包可能已改了一半,调用方应整份丢弃。
bool paste_slides(PptxPackage& package, const PptxPackage& source, const SlidePaste& paste, std::string& error);

} // namespace acecode::slides

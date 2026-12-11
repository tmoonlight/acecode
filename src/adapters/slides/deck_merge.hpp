#pragma once

// 编辑器里正在改、对话里的 AI 也改了同一个文件时,把两边合起来(docs/slides.md)。

#include <optional>
#include <string>

namespace acecode::slides {

// base 是两边分开之前的内容。改的不是同一处就合并:不同的页面各取各的,同一页里按对象合。
// 两边动了同一个对象、或都改了页面顺序这类整体结构时返回 nullopt,交给用户选。
// 比较之前三边都补齐中日韩文字的语言标记(结果里也带着),存盘时补的标记不会被当成别处的修改。
std::optional<std::string> merge_decks(const std::string& base, const std::string& mine, const std::string& theirs);

} // namespace acecode::slides

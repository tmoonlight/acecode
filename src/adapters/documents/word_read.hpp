#pragma once

// 把 .docx 写成给模型看的文字(docx_read),以及网页预览要的段落清单和带编号的副本。

#include "word_model.hpp"

#include <cstddef>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>

namespace acecode::documents {

// 第 first 到 last 段(从 1 数),超过 max_bytes 就停下来并写明从哪里接着读。
std::string describe_word(const Package& package, const WordDocument& document, std::size_t first, std::size_t last,
                          std::size_t max_bytes);

// 网页用:每段的编号、文字、样式,不能改的写明原因。
nlohmann::json word_outline(const WordDocument& document);

// 只给预览用的副本:每个编了号的段落开头加一个书签,名字是 prefix 加编号。绝不写回用户的文件。
struct WordPreviewCopy {
    std::string bytes;
    std::string prefix;
};
std::optional<WordPreviewCopy> word_preview_copy(const Package& package, const WordDocument& document);

} // namespace acecode::documents

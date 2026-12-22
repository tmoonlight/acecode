#pragma once

// 一个 Word 段落里的文字(docs/documents.md)。
//
// 对外的写法:一段是一个字符串,U+000B 是段内换行,制表符照写;图片、公式、脚注这些不是文字的东西
// 显示成 [[picture]] 这样的记号。改文字时只换不同的那几个字,记号要原样留着,动到它就拒绝。
// 所有函数都收一个完整的 <w:p> 元素,返回新的一个或几个。

#include "word_model.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace acecode::documents {

struct WordAtom {
    enum class Kind { Text, Tab, Break, Object };
    Kind kind = Kind::Text;
    int node = -1;
    int run = -1;             // 所在的 w:r,公式这类不在 run 里的是 -1
    int link = -1;            // 所在的 w:hyperlink
    std::string text;
    std::size_t begin = 0;    // 在整段文字里的起点(字节)
    std::string locked;       // 不能改的原因,空表示能改
    std::size_t before = 0;   // 紧挨着它所在的整块内容(run、链接、域)之前 / 之后的 XML 位置
    std::size_t after = 0;
    std::size_t end() const { return begin + text.size(); }
};

struct WordLine {
    std::vector<WordAtom> atoms;
    std::string text;
    bool revised = false;     // 有还没接受或拒绝的修订,这一段的文字不能改
    FieldStack fields_after;  // 段落结束时还没结束的域
};

WordLine read_line(const XmlDocument& doc, int paragraph, FieldStack fields);

// 段落里有修订时的拒绝理由,接在段落编号后面说。
extern const char* const kRevisedParagraph;

struct WordFormat {
    std::optional<bool> bold;
    std::optional<bool> italic;
    std::optional<bool> underline;
    std::optional<bool> strike;
    std::optional<double> size;        // 磅
    std::optional<std::string> color;  // RRGGBB
    std::optional<std::string> font;
    std::optional<std::string> align;  // left / center / right / both
    bool changes_runs() const { return bold || italic || underline || strike || size || color || font; }
    bool empty() const { return !changes_runs() && !align; }
};

// 把整段文字换成 text。text 里的换行(\n)把段落分成几段,各部分保留自己的格式。
// tail_style:在段尾分出来的新段落改用这个样式(标题后面接正文),空表示沿用。
// 做不了时返回空表,error 写原因。
std::vector<std::string> with_text(const std::string& paragraph, const FieldStack& fields, const std::string& text,
                                   const std::string& tail_style, std::string& error);

// 查找替换,可以跨越格式不同的几截文字。count 加上替换的处数。
std::optional<std::string> with_replacement(const std::string& paragraph, const FieldStack& fields, const std::string& find,
                                            const std::string& replacement, int& count, std::string& error);

// match 为空时作用于整段;否则只作用于与它相同的文字,count 是找到的处数(对齐总是整段)。
std::string with_format(const std::string& paragraph, const FieldStack& fields, const WordFormat& format,
                        const std::string& match, int& count);

// 只作用于第 begin 到 end 个字节;盖住整段文字时与上面 match 为空相同。
std::string with_format_at(const std::string& paragraph, const FieldStack& fields, const WordFormat& format, std::size_t begin, std::size_t end);

// second 的内容接到 first 末尾,段落格式照 first。
std::string joined(const std::string& first, const std::string& second);

std::string with_style(const std::string& paragraph, const std::string& style_id);

// 在整段文字的第 at 个字节处放一个不占位置的标记(批注的起止)。opening 时紧挨着后面的字放,否则紧跟着前面的字放。
std::string with_marker(const std::string& paragraph, const FieldStack& fields, std::size_t at, bool opening, const std::string& marker);

// 一截文字写成 run 里的内容:制表符和段内换行写成各自的元素。
std::string run_content(const std::string& prefix, const std::string& text);

// 跟在 model 后面的新段落:沿用段落和文字格式;style_id 非空时只用这个样式。
std::string new_paragraph(const std::string& model, const std::string& style_id, const std::string& text);

} // namespace acecode::documents

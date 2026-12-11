#pragma once

// 一个文本框里的文字:读成一段段,改完只重写动过的那几段(docs/slides.md)。
//
// 对外的写法:每段一行;行首的制表符个数是大纲级别;段内换行是 U+000B。

#include "xml_spans.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace acecode::slides {

struct TextFormat {
    std::optional<bool> bold;
    std::optional<bool> italic;
    std::optional<bool> underline;
    std::optional<double> size;        // 磅
    std::optional<std::string> color;  // RRGGBB
    std::optional<std::string> font;
    std::optional<std::string> align;  // l / ctr / r / just
    bool changes_runs() const { return bold || italic || underline || size || color || font; }
    bool empty() const { return !changes_runs() && !align; }
};

// body 是 txBody 元素。
std::string body_text(const XmlDocument& doc, int body);

// 新旧段落按内容对齐:没变的段落逐字节不动,改过的段落只换不同的那几个字,其余文字的格式不变;
// 多出来的段落沿用前一段的格式。段落里有公式之类认不出的内容又要改它时失败,error 写原因。
std::optional<std::string> body_with_text(const XmlDocument& doc, int body, const std::string& text, std::string* error);

// 在每段里查找替换,可以跨越格式不同的几截文字。count 加上替换的处数。
std::optional<std::string> body_with_replacement(const XmlDocument& doc, int body, const std::string& find,
                                                 const std::string& replacement, int& count, std::string* error);

// match 为空时作用于全部文字;否则只作用于与它相同的文字,count 是找到的处数(对齐方式总是整段)。
std::string body_with_format(const XmlDocument& doc, int body, const TextFormat& format,
                             const std::string& match, int& count);

// 给 text 标的语言:不含中日韩文字时是空串;否则优先用 part(整个部件的 XML)里已经用着的中日韩语言,
// 有假名的是 ja-JP,都没有时按文字定(谚文 ko-KR,其余 zh-CN)。新写的文字都要带上,
// PowerPoint 按它决定用不用标点不放行首的断行规则。
std::string east_asian_language(std::string_view part, std::string_view text);

// 有中日韩文字、却有几截没标语言的段落,把这几截标上(规则同上);别的段落、已经标了的那几截原样。
// 页面引擎写的文字不带语言,编辑器存盘时用。没有要补的返回 nullopt。
std::optional<std::string> body_with_languages(const XmlDocument& doc, int body);

// ---- 拼 XML 用的小工具,形状和页面的修改也用 ----

// 元素名前缀,带冒号(a:p → "a:")。
std::string name_prefix(const XmlNode& node);
std::string node_xml(const XmlDocument& doc, int index);
// 往一个元素里放子元素:先去掉 replaces 里列的,再按 order 规定的先后插到正确位置。element 是完整的一个元素。
std::string with_child(const std::string& element, const std::vector<std::string_view>& order,
                       const std::vector<std::string_view>& replaces, std::string_view local, const std::string& child);
std::string with_attribute(const std::string& element, std::string_view name, const std::string& value);
std::string solid_fill(const std::string& prefix, const std::string& rgb);
// 六种填充写法,换填充时要先去掉原来的那种。
const std::vector<std::string_view>& fill_kinds();

} // namespace acecode::slides

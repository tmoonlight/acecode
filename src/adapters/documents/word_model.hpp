#pragma once

// 一份 .docx 正文的结构:编了号的段落、表格位置、样式(docs/documents.md)。
//
// 段落编号是正文里 w:p 的顺序号,从 1 起,包括表格里的;文本框里的不编号。
// 对话工具、网页预览和修改指令都用这里的编号,计数规则只有 number_paragraphs 一份。

#include "ooxml/package.hpp"
#include "ooxml/xml_spans.hpp"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace acecode::documents {

using namespace acecode::ooxml;

// 还没结束的一个域(目录、页码、超链接……)。域可以跨段落,所以每段都记着开头处的状态。
struct FieldFrame {
    std::string instruction;
    bool in_result = false;  // 已经过了 separate,后面的文字是显示出来的结果
    bool generated() const;  // 结果由 Word 自动生成,改了也会被更新冲掉
};
using FieldStack = std::vector<FieldFrame>;

struct WordParagraph {
    int node = -1;           // word/document.xml 里的 w:p
    int table = 0;           // 在第几张表里(正文里表格的顺序号,从 1 起),0 表示不在表格里
    int row = 0;             // 最里层表格的行、列,从 1 起
    int column = 0;
    FieldStack fields;       // 段落开始时还没结束的域
};

struct WordStyle {
    std::string id;
    std::string name;
    std::string next;        // 回车后下一段用的样式编号,空表示同一个
    bool is_default = false;
};

struct WordTable {
    int node = -1;
    int rows = 0;
    int columns = 0;         // 最宽一行的单元格数
};

struct WordDocument {
    std::string part;                      // word/document.xml
    std::unique_ptr<XmlDocument> doc;
    std::string prefix;                    // 元素名前缀,通常是 "w:"
    std::vector<WordParagraph> paragraphs; // 第 n 段在 [n - 1]
    std::vector<WordTable> tables;
    std::vector<WordStyle> styles;         // 只有段落样式

    const WordStyle* style_by_id(const std::string& id) const;
    // 名字或编号,不分大小写和空格("Heading 1"、"heading1"、"标题 1")。
    const WordStyle* find_style(const std::string& name) const;
    const WordStyle* default_style() const;
};

// 不是 Word 文件时返回空指针,error 写原因。
std::unique_ptr<Package> open_word(std::string bytes, std::string* error);
std::optional<WordDocument> load_word(const Package& package, std::string* error);

// word/settings.xml 里与修改有关的两项。
struct WordSettings {
    std::string protection;       // 限制编辑的种类:readOnly / comments / forms / trackedChanges;空串是没有限制
    bool track_changes = false;   // 「修订」开着
};
WordSettings word_settings(const Package& package, const WordDocument& document);

// 段落的样式编号;没写就是空串。
std::string paragraph_style(const XmlDocument& doc, int paragraph);

} // namespace acecode::documents

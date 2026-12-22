#pragma once

// 从头到尾一个标签一个标签地读 XML,不建树。
//
// 大表格的工作表 XML 有上百 MB,每个元素都建一个 XmlNode 内存吃不消;工作表和共享字符串用它读,
// 其余部件用 XmlDocument。

#include <cstddef>
#include <string>
#include <string_view>

namespace acecode::ooxml {

struct XmlTag {
    std::string_view name;      // 带前缀
    std::string_view local;     // 去掉前缀
    std::string_view head;      // 标签名之后、'>' 之前的原文
    std::size_t begin = 0;      // '<'
    std::size_t end = 0;        // '>' 之后
    bool closing = false;       // </x>
    bool self_closing = false;  // <x/>

    bool has(std::string_view attribute) const;
    std::string_view raw(std::string_view attribute) const; // 引号里的原文;没有就是空
    std::string value(std::string_view attribute) const;    // 展开实体
};

class XmlScanner {
public:
    explicit XmlScanner(std::string_view text, std::size_t at = 0) : text_(text), at_(at) {}

    // 读下一个标签,跳过注释、处理指令和 CDATA。到结尾或内容不完整时返回 false。
    bool next(XmlTag& tag);
    // tag 是刚读到的开始标签:跳到它的结束标签之后,返回结束标签的 '<' 的位置;不成对返回 npos。
    std::size_t skip(const XmlTag& tag);

private:
    std::string_view text_;
    std::size_t at_ = 0;
};

} // namespace acecode::ooxml

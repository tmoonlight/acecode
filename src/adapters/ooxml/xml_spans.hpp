#pragma once

// 按原文位置读写 XML(docs/slides.md、docs/documents.md)。
//
// 改 PPT / Word / Excel 时只动要改的那几个字节:解析只记录每个元素和属性在原文里的位置,
// 修改是一组「把 [begin, end) 换成 replacement」,没碰到的内容逐字节不变。
// 不用会整份重新输出的 XML 库,就是为了这一点。
//
// 只处理 Office 会写出的 XML:UTF-8、没有 DTD。遇到 DTD 或不成对的标签直接算解析失败。

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace acecode::ooxml {

struct XmlAttribute {
    std::string_view name;       // 带前缀的原名,如 r:id
    std::string_view raw_value;  // 引号里的原文,实体没有展开
    std::size_t begin = 0;       // 属性名起点
    std::size_t end = 0;         // 右引号之后
};

struct XmlNode {
    std::string_view name;       // 带前缀的原名,如 p:sp
    std::string_view local;      // 去掉前缀,如 sp
    int parent = -1;
    std::size_t begin = 0;       // 开始标签的 '<'
    std::size_t open_end = 0;    // 开始标签的 '>' 之后
    std::size_t close_begin = 0; // 结束标签的 '<';自闭合时等于 open_end
    std::size_t end = 0;         // 整个元素之后
    bool self_closing = false;
    std::vector<XmlAttribute> attributes;
    std::vector<int> children;

    // 按原名找属性;name 不带前缀时也匹配不到带前缀的同名属性。
    const XmlAttribute* attribute(std::string_view wanted) const;
    std::string value(std::string_view wanted) const; // 展开实体;没有就是空串
};

struct XmlEdit {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string replacement;
};

class XmlDocument {
public:
    // 解析失败返回 nullopt。文档自己持有原文,节点里的 string_view 指向它。
    static std::optional<XmlDocument> parse(std::string text);

    XmlDocument(XmlDocument&&) noexcept;
    XmlDocument& operator=(XmlDocument&&) noexcept;
    XmlDocument(const XmlDocument&) = delete;
    XmlDocument& operator=(const XmlDocument&) = delete;
    ~XmlDocument();

    const std::string& text() const;
    const std::vector<XmlNode>& nodes() const { return nodes_; }
    const XmlNode& node(int index) const { return nodes_[static_cast<std::size_t>(index)]; }
    int root() const { return 0; }

    // 子元素 / 任意后代,按去前缀的名字找;找不到返回 -1。
    int child(int parent, std::string_view local) const;
    int descendant(int ancestor, std::string_view local) const;
    std::vector<int> children(int parent, std::string_view local) const;
    std::vector<int> descendants(int ancestor, std::string_view local) const;
    int ancestor(int index, std::string_view local) const;

    // 元素开始标签与结束标签之间的原文(自闭合为空)。
    std::string_view inner(int index) const;
    // 元素里直接的文字,展开实体;只用于 a:t 这类只含文字的元素。
    std::string text_of(int index) const;
    // 该位置上某个命名空间用的前缀(不含冒号);默认命名空间返回空串,没声明返回 nullopt。
    std::optional<std::string> prefix_for(int index, std::string_view uri) const;

private:
    XmlDocument();
    std::unique_ptr<std::string> text_; // 移动时地址不变,节点里的 string_view 才不会失效
    std::vector<XmlNode> nodes_;
};

std::string xml_unescape(std::string_view raw);
std::string xml_escape_text(std::string_view text);
std::string xml_escape_attribute(std::string_view text);

// 应用一组修改。完全落在另一处修改里面的小修改丢掉;部分重叠说明调用方算错了,返回 nullopt。
std::optional<std::string> apply_xml_edits(const std::string& text, std::vector<XmlEdit> edits);

// 改 / 加 / 删一个属性的修改。
XmlEdit set_attribute_edit(const XmlNode& node, std::string_view name, std::string_view value);
XmlEdit remove_node_edit(const XmlNode& node);

// 用到了、但在那个位置没有声明的命名空间前缀。有一个 Office 就打不开整份文件。
// Open XML SDK 生成的文件把声明写在每个小元素上,往旁边加一个同前缀的元素就会缺。
std::vector<std::string> undeclared_prefixes(const XmlDocument& doc);
// 给缺声明的元素补上声明:先用文档别处对同一前缀的声明,没有就用 usual 里给的惯用含义(前缀 → 网址)。
std::string declare_prefixes(std::string xml, std::map<std::string, std::string> usual);

} // namespace acecode::ooxml

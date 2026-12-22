#pragma once

// 文件自带的批注:Word 和 Excel 共用的样子和写法(docs/documents.md)。
//
// 批注是别人写在文件里的话,不是用户对 AI 说的:给模型看时每行加引用前缀并写明作者。

#include "ooxml/package.hpp"

#include <cstddef>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace acecode::documents {

using namespace acecode::ooxml;

struct CommentMessage {
    std::string author;
    std::string date;   // 2026-12-22T19:01:00,结尾有 Z 的是世界时间,没有的是写批注那台机器的当地时间
    std::string text;
};

struct DocumentComment {
    std::string id;     // 修改指令按它找:Word 是批注编号,Excel 是格子的地址(一格只有一串)
    std::string place;  // 与读取工具的写法相同:paragraph 5、Sheet1!B2;不在编了号的段落里时是空串
    std::string quote;  // Word:被批的文字,太长只留开头
    bool resolved = false;
    bool note = false;  // Excel 的旧式备注:没有回复和解决
    std::vector<CommentMessage> messages; // 第一条是批注本身,后面是回复
    // Word:从第 first 段的第 start 个字到第 last 段的第 end 个字。只数看得见的字(见 visible_characters),
    // 一样大说明批在一个点上。
    std::size_t first = 0;
    std::size_t last = 0;
    std::size_t start = 0;
    std::size_t end = 0;
};

// 给模型看的写法;一条都没有时返回空串。
std::string describe_comments(const std::vector<DocumentComment>& comments, std::size_t max_bytes);
nlohmann::json comments_json(const std::vector<DocumentComment>& comments);

// 不算空白的字,每个带着它在原文里的位置。页面画出来的空白与文件里的写法不同,两边都按这个数。
struct VisibleCharacter {
    char32_t code = 0;
    std::size_t begin = 0;
    std::size_t end = 0;
    std::size_t units() const { return code > 0xFFFF ? 2 : 1; } // 在网页里占几位
};
std::vector<VisibleCharacter> visible_characters(std::string_view text);
std::size_t visible_length(std::string_view text);

// ---- 写 ----

// 撤销时发现那几处后来又变过。
constexpr const char* kChangedAgain = "what this edit changed has been changed again since";

std::string local_timestamp();  // Word 的写法:当地时间,后面也带 Z
std::string utc_timestamp();    // Excel 的写法:世界时间,不带 Z
std::string initial_of(const std::string& author);
// 命名空间前缀随文件变,只认去掉前缀的属性名。
std::string attribute_of(const XmlNode& node, std::string_view local);
// 部件不存在或读不了时返回 nullopt。
std::optional<XmlDocument> parsed_part(const Package& package, const std::string& part);

// Office 自带的关系类型和命名空间有两套写法,按主部件用的那套来。
bool strict_format(const XmlDocument& main);
std::string office_relation(bool strict, std::string_view kind);

// 与 owner 相连、关系类型以 /kind 结尾的部件;没有返回空串。
std::string related_part(const Package& package, const std::string& owner, std::string_view kind);
struct NewPart {
    std::string relation;      // 关系类型,完整网址
    std::string_view type;     // 内容类型
    std::string name;          // 部件名,已经有同名的就换编号
    std::string xml;
};
// 已经有了就用原来的,没有就新建并登记。返回部件名。
std::string ensure_related_part(Package& package, const std::string& owner, const NewPart& part);

// 根元素末尾加一个子元素。
void append_element(std::string& xml, const std::string& element);
// 根元素上这个命名空间的前缀(带冒号);没有就声明一个,并写进 mc:Ignorable,不认识它的程序才会跳过而不是报错。
std::string root_prefix(std::string& xml, const std::string& uri, const std::string& wanted);

} // namespace acecode::documents

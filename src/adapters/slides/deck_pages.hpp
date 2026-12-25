#pragma once

// 页面级的修改:新建、复制、删除、换位置、写备注。页码都从 0 数。
// 失败时 error 写原因(英文,给模型看);包可能已改了一半,调用方应整份丢弃。

#include "pptx_package.hpp"

#include <cstddef>
#include <set>
#include <string>
#include <vector>

namespace acecode::slides {

// 在第 after 页后面加一页(after 等于页数时不合法)。layout 为空时沿用第 after 页的版式。
// texts 依次填进新页面的占位符。
bool add_slide(PptxPackage& package, std::size_t after, const std::string& layout,
               const std::vector<std::string>& texts, std::string& error);
// 副本紧跟在原页后面,备注一起复制,批注不复制。
bool duplicate_slide(PptxPackage& package, std::size_t index, std::string& error);
// 一起去掉只有这一页用到的部件、别的页跳到它的链接。至少留一页。
bool delete_slide(PptxPackage& package, std::size_t index, std::string& error);
// 移动之后它是第 to 页。
bool move_slide(PptxPackage& package, std::size_t from, std::size_t to, std::string& error);

// 放映时跳过这一页,或恢复。
bool set_hidden(PptxPackage& package, std::size_t index, bool hidden, std::string& error);

bool set_notes(PptxPackage& package, std::size_t index, const std::string& text, std::string& error);

// 把已经写好的页面部件登记成从 0 数的第 at 页(0 是最前面),归在前一页的分节里;放在最前面时归在第一个分节。
bool insert_slide(PptxPackage& package, std::size_t at, const std::string& part, std::string& error);
// 备注页必须挂在备注母版上;很多不是 PowerPoint 生成的文件没有母版,补一个最简单的。做不了返回空串。
std::string ensure_notes_master(PptxPackage& package, std::string& error);
// 去掉 part 里用这些关系的超链接,连同关系。
void drop_links(PptxPackage& package, const std::string& part, const std::set<std::string>& ids);

// 照版式里的一个占位符(ph 元素)做一个空的。用 a: / p: 前缀。
std::string placeholder_shape(const XmlNode& holder, int id, const std::string& name);

// 生成的 XML 用的是过渡版命名空间;严格版文件不支持加新内容。
bool is_transitional(const PptxPackage& package);

} // namespace acecode::slides

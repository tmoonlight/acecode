#pragma once

// 拼 XML 元素用的小工具:取一个元素的原文、加改属性、按规定的先后放子元素。

#include "xml_spans.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace acecode::ooxml {

// 元素名前缀,带冒号(a:p → "a:")。
std::string name_prefix(const XmlNode& node);
std::string node_xml(const XmlDocument& doc, int index);
// 往一个元素里放子元素:先去掉 replaces 里列的,再按 order 规定的先后插到正确位置。element 是完整的一个元素。
std::string with_child(const std::string& element, const std::vector<std::string_view>& order,
                       const std::vector<std::string_view>& replaces, std::string_view local, const std::string& child);
std::string with_attribute(const std::string& element, std::string_view name, const std::string& value);

// 文字元素(<t>)里显示的字:没有标 xml:space="preserve" 时,Office 会去掉首尾空格(全角空格不算)。
std::string shown_text(std::string text, std::string_view space);

} // namespace acecode::ooxml

#pragma once

// 搜索结果页解析共用的标签扫描(360 / 百度 / 搜狗)。只认标签边界和少数属性,不建 DOM:
// script / style 的内容与 HTML 注释整体跳过,里面引号中的标签不会被当成页面结构。

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace acecode::web_search::html_scan {

struct Tag {
    std::string_view name;
    std::string_view attributes;
    std::size_t start = 0;  // '<' 的位置
    bool closing = false;
};

// 从 pos 起找下一个标签,pos 移到标签之后(script / style 移到闭合标签之后)。
// 注释也返回一次(name 为空)。没有更多标签返回 false。
bool next_tag(std::string_view html, std::size_t& pos, Tag& tag);

// 属性值(原文,未解码实体);没有该属性返回空。属性之间没有空白也能认。
std::string_view attr(std::string_view attributes, std::string_view wanted);

// class 里有一个词满足 match。
bool any_class(std::string_view attributes, const std::function<bool(std::string_view)>& match);
bool has_class(std::string_view attributes, std::string_view wanted);

struct Element {
    std::string_view attributes;
    std::string_view content;
};

// 从 pos 起找下一个满足 match 的开始标签,按同名标签计深度取到闭合标签为止;pos 移到
// 闭合标签之后。找不到闭合标签返回 false。
bool find_element_if(std::string_view html, std::size_t& pos,
                     const std::function<bool(const Tag&)>& match, Element& out);
bool find_element(std::string_view html, std::size_t& pos, std::string_view name,
                  std::string_view class_name, Element& out);
Element first_element(std::string_view html, std::string_view name,
                      std::string_view class_name = {});

// 满足 match 的开始标签的位置,按出现顺序。用来把结果页切成块:每块从一个结果容器开始,
// 到下一个结果容器为止,容器没闭合(页面写坏了)也不影响后面的结果。
std::vector<std::size_t> tag_starts(std::string_view html,
                                    const std::function<bool(const Tag&)>& match);

// 去掉标签、解码实体、折叠空白。
std::string plain_text(std::string_view html);

} // namespace acecode::web_search::html_scan

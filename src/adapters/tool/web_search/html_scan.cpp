#include "html_scan.hpp"

#include "html_utils.hpp"

namespace acecode::web_search::html_scan {
namespace {

using View = std::string_view;
constexpr View kSpace = " \t\r\n\f";

bool block_boundary(View name) {
    for (const View block : {"br", "div", "p", "li", "tr", "td", "h1", "h2", "h3", "h4"}) {
        if (name == block) return true;
    }
    return false;
}

} // namespace

bool next_tag(View html, std::size_t& pos, Tag& tag) {
    pos = html.find('<', pos);
    if (pos == View::npos) return false;
    const auto start = pos++;
    if (html.substr(start, 4) == "<!--") {
        const auto end = html.find("-->", pos + 3);
        pos = end == View::npos ? html.size() : end + 3;
        tag = {{}, {}, start, false};
        return true;
    }
    const bool closing = pos < html.size() && html[pos] == '/';
    if (closing) ++pos;
    const auto name_end = html.find_first_of(" \t\r\n\f/>", pos);
    if (name_end == View::npos) return false;
    const View name = html.substr(pos, name_end - pos);
    char quote = 0;
    for (pos = name_end; pos < html.size(); ++pos) {
        const char c = html[pos];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            tag = {name, html.substr(name_end, pos - name_end), start, closing};
            ++pos;
            if (!closing && (name == "script" || name == "style")) {
                const auto close = html.find(name == "script" ? "</script>" : "</style>", pos);
                pos = close == View::npos ? html.size() : close + name.size() + 3;
            }
            return true;
        }
    }
    return false;
}

View attr(View attributes, View wanted) {
    std::size_t pos = 0;
    while ((pos = attributes.find_first_not_of(kSpace, pos)) != View::npos) {
        const auto start = pos;
        pos = attributes.find_first_of(" \t\r\n\f=", pos);
        if (pos == View::npos) break;
        const View key = attributes.substr(start, pos - start);
        pos = attributes.find_first_not_of(kSpace, pos);
        if (pos == View::npos || attributes[pos] != '=') continue;
        pos = attributes.find_first_not_of(kSpace, pos + 1);
        if (pos == View::npos) break;
        const char quote = attributes[pos];
        const bool quoted = quote == '"' || quote == '\'';
        if (quoted) ++pos;
        const auto end = quoted ? attributes.find(quote, pos)
                                : attributes.find_first_of(kSpace, pos);
        if (key == wanted) return attributes.substr(pos, end - pos);
        pos = end == View::npos ? attributes.size() : end + quoted;
    }
    return {};
}

bool any_class(View attributes, const std::function<bool(View)>& match) {
    const auto classes = attr(attributes, "class");
    std::size_t pos = 0;
    while ((pos = classes.find_first_not_of(kSpace, pos)) != View::npos) {
        const auto end = classes.find_first_of(kSpace, pos);
        if (match(classes.substr(pos, end - pos))) return true;
        pos = end;
    }
    return false;
}

bool has_class(View attributes, View wanted) {
    return any_class(attributes, [wanted](View word) { return word == wanted; });
}

bool find_element_if(View html, std::size_t& pos, const std::function<bool(const Tag&)>& match,
                     Element& out) {
    Tag tag{};
    while (next_tag(html, pos, tag)) {
        if (tag.closing || tag.name.empty() || !match(tag)) continue;
        const View name = tag.name;
        out.attributes = tag.attributes;
        const auto start = pos;
        int depth = 1;
        while (next_tag(html, pos, tag)) {
            if (tag.name != name) continue;
            depth += tag.closing ? -1 : 1;
            if (depth == 0) {
                out.content = html.substr(start, tag.start - start);
                return true;
            }
        }
    }
    return false;
}

bool find_element(View html, std::size_t& pos, View name, View class_name, Element& out) {
    return find_element_if(html, pos, [name, class_name](const Tag& tag) {
        return tag.name == name && (class_name.empty() || has_class(tag.attributes, class_name));
    }, out);
}

Element first_element(View html, View name, View class_name) {
    std::size_t pos = 0;
    Element element{};
    find_element(html, pos, name, class_name, element);
    return element;
}

std::vector<std::size_t> tag_starts(View html, const std::function<bool(const Tag&)>& match) {
    std::vector<std::size_t> starts;
    std::size_t pos = 0;
    Tag tag{};
    while (next_tag(html, pos, tag)) {
        if (!tag.closing && !tag.name.empty() && match(tag)) starts.push_back(tag.start);
    }
    return starts;
}

std::string plain_text(View html) {
    std::string text;
    std::size_t pos = 0;
    auto start = pos;
    Tag tag{};
    while (next_tag(html, pos, tag)) {
        text.append(html.substr(start, tag.start - start));
        // 行内标签(<em> 高亮)两边不加空格,中文词不能被拆开;块级标签之间要隔开。
        if (block_boundary(tag.name)) text.push_back(' ');
        start = pos;
    }
    text.append(html.substr(start));
    return collapse_whitespace(html_decode_entities(text));
}

} // namespace acecode::web_search::html_scan

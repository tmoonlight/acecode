#include "xml_scan.hpp"

#include "xml_spans.hpp"

namespace acecode::ooxml {
namespace {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// 在 head 里找一个属性,返回引号里的范围;没有返回 {npos, npos}。
std::pair<std::size_t, std::size_t> find_attribute(std::string_view head, std::string_view wanted) {
    std::size_t at = 0;
    while (at < head.size()) {
        while (at < head.size() && is_space(head[at])) ++at;
        const auto start = at;
        while (at < head.size() && head[at] != '=' && !is_space(head[at])) ++at;
        const auto name = head.substr(start, at - start);
        while (at < head.size() && head[at] != '"' && head[at] != '\'') ++at;
        if (at >= head.size()) break;
        const auto close = head.find(head[at], at + 1);
        if (close == std::string_view::npos) break;
        if (name == wanted) return {at + 1, close};
        at = close + 1;
    }
    return {std::string_view::npos, std::string_view::npos};
}

} // namespace

bool XmlTag::has(std::string_view attribute) const { return find_attribute(head, attribute).first != std::string_view::npos; }

std::string_view XmlTag::raw(std::string_view attribute) const {
    const auto [begin, stop] = find_attribute(head, attribute);
    return begin == std::string_view::npos ? std::string_view{} : head.substr(begin, stop - begin);
}

std::string XmlTag::value(std::string_view attribute) const { return xml_unescape(raw(attribute)); }

bool XmlScanner::next(XmlTag& tag) {
    while (true) {
        const auto open = text_.find('<', at_);
        if (open == std::string_view::npos || open + 1 >= text_.size()) return false;
        const auto rest = text_.substr(open);
        const auto skip_to = [this, open](std::string_view close) {
            const auto found = text_.find(close, open);
            at_ = found == std::string_view::npos ? text_.size() : found + close.size();
        };
        if (rest.substr(0, 4) == "<!--") {
            skip_to("-->");
            continue;
        }
        if (rest.substr(0, 9) == "<![CDATA[") {
            skip_to("]]>");
            continue;
        }
        if (rest[1] == '?' || rest[1] == '!') {
            skip_to(">");
            continue;
        }
        // 属性值里可以有 '>'。
        auto at = open + 1;
        char quote = '\0';
        for (; at < text_.size(); ++at) {
            const char c = text_[at];
            if (quote) {
                if (c == quote) quote = '\0';
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '>') {
                break;
            }
        }
        if (at >= text_.size()) return false;
        tag.begin = open;
        tag.end = at + 1;
        tag.closing = text_[open + 1] == '/';
        tag.self_closing = !tag.closing && text_[at - 1] == '/';
        const auto start = open + (tag.closing ? 2 : 1);
        const auto stop = tag.self_closing ? at - 1 : at;
        auto name_end = start;
        while (name_end < stop && !is_space(text_[name_end])) ++name_end;
        tag.name = text_.substr(start, name_end - start);
        const auto colon = tag.name.find(':');
        tag.local = colon == std::string_view::npos ? tag.name : tag.name.substr(colon + 1);
        tag.head = text_.substr(name_end, stop - name_end);
        at_ = tag.end;
        return true;
    }
}

std::size_t XmlScanner::skip(const XmlTag& tag) {
    if (tag.closing || tag.self_closing) return tag.end;
    int depth = 1;
    XmlTag inner;
    while (next(inner)) {
        if (inner.closing) --depth;
        else if (!inner.self_closing) ++depth;
        if (depth == 0) return inner.name == tag.name ? inner.begin : std::string_view::npos;
    }
    return std::string_view::npos;
}

} // namespace acecode::ooxml

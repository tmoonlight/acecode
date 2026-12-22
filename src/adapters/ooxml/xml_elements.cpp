#include "xml_elements.hpp"

#include <algorithm>

namespace acecode::ooxml {

std::string name_prefix(const XmlNode& node) {
    return std::string(node.name.substr(0, node.name.size() - node.local.size()));
}

std::string node_xml(const XmlDocument& doc, int index) {
    const auto& node = doc.node(index);
    return doc.text().substr(node.begin, node.end - node.begin);
}

std::string with_attribute(const std::string& element, std::string_view name, const std::string& value) {
    const auto doc = XmlDocument::parse(element);
    if (!doc) return element;
    return apply_xml_edits(element, {set_attribute_edit(doc->node(0), name, value)}).value_or(element);
}

std::string with_child(const std::string& element, const std::vector<std::string_view>& order,
                       const std::vector<std::string_view>& replaces, std::string_view local, const std::string& child) {
    const auto doc = XmlDocument::parse(element);
    if (!doc) return element;
    const auto& node = doc->node(0);
    if (node.self_closing) {
        const auto slash = element.rfind('/');
        return element.substr(0, slash) + ">" + child + "</" + std::string(node.name) + ">";
    }
    const auto rank = [&order](std::string_view name) {
        return std::find(order.begin(), order.end(), name) - order.begin();
    };
    std::vector<XmlEdit> edits;
    auto place = node.close_begin;
    for (auto it = node.children.rbegin(); it != node.children.rend(); ++it) {
        const auto& item = doc->node(*it);
        const bool replaced = std::find(replaces.begin(), replaces.end(), item.local) != replaces.end();
        if (replaced) edits.push_back(remove_node_edit(item));
        if (replaced || rank(item.local) > rank(local)) place = item.begin;
    }
    // 插入点可能正好是被去掉的那个元素的起点,并成一处修改。
    for (auto& edit : edits) {
        if (edit.begin != place) continue;
        edit.replacement = child;
        return apply_xml_edits(element, std::move(edits)).value_or(element);
    }
    edits.push_back({place, place, child});
    return apply_xml_edits(element, std::move(edits)).value_or(element);
}

std::string shown_text(std::string text, std::string_view space) {
    if (space == "preserve") return text;
    const auto end = text.find_last_not_of(" \t\r\n");
    if (end == std::string::npos) return {};
    const auto begin = text.find_first_not_of(" \t\r\n");
    return text.substr(begin, end + 1 - begin);
}

} // namespace acecode::ooxml

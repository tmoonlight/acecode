#include "xml_spans.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <set>

namespace acecode::slides {
namespace {

constexpr std::size_t kMaxDepth = 256;

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

bool is_name_char(char c) {
    const auto u = static_cast<unsigned char>(c);
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '-' || c == '.' || c == ':' || u >= 0x80;
}

std::string_view local_name(std::string_view name) {
    const auto colon = name.find(':');
    return colon == std::string_view::npos ? name : name.substr(colon + 1);
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// XML 1.0 不允许出现的控制字符;写进文件 PowerPoint 会拒绝打开。
bool is_forbidden_control(char c) {
    const auto u = static_cast<unsigned char>(c);
    return u < 0x20 && c != '\t' && c != '\n' && c != '\r';
}

} // namespace

const XmlAttribute* XmlNode::attribute(std::string_view wanted) const {
    for (const auto& item : attributes) {
        if (item.name == wanted) return &item;
    }
    return nullptr;
}

std::string XmlNode::value(std::string_view wanted) const {
    const auto* found = attribute(wanted);
    return found ? xml_unescape(found->raw_value) : std::string{};
}

XmlDocument::XmlDocument() = default;
XmlDocument::XmlDocument(XmlDocument&&) noexcept = default;
XmlDocument& XmlDocument::operator=(XmlDocument&&) noexcept = default;
XmlDocument::~XmlDocument() = default;

const std::string& XmlDocument::text() const { return *text_; }

std::optional<XmlDocument> XmlDocument::parse(std::string source) {
    XmlDocument doc;
    doc.text_ = std::make_unique<std::string>(std::move(source));
    const std::string_view text(*doc.text_);
    std::vector<int> open;
    std::size_t at = 0;
    // UTF-8 BOM
    if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") at = 3;

    const auto skip_to = [&text](std::size_t from, std::string_view mark) -> std::size_t {
        const auto found = text.find(mark, from);
        return found == std::string_view::npos ? std::string_view::npos : found + mark.size();
    };

    while (at < text.size()) {
        const auto lt = text.find('<', at);
        const auto run = text.substr(at, (lt == std::string_view::npos ? text.size() : lt) - at);
        if (open.empty() && !std::all_of(run.begin(), run.end(), is_space)) return std::nullopt;
        if (lt == std::string_view::npos) break;
        const auto rest = text.substr(lt);
        if (rest.rfind("<?", 0) == 0) {
            at = skip_to(lt, "?>");
        } else if (rest.rfind("<!--", 0) == 0) {
            at = skip_to(lt + 4, "-->");
        } else if (rest.rfind("<![CDATA[", 0) == 0) {
            if (open.empty()) return std::nullopt;
            at = skip_to(lt, "]]>");
        } else if (rest.rfind("<!", 0) == 0) {
            return std::nullopt; // DTD
        } else if (rest.rfind("</", 0) == 0) {
            if (open.empty()) return std::nullopt;
            std::size_t p = lt + 2;
            while (p < text.size() && is_name_char(text[p])) ++p;
            auto& node = doc.nodes_[static_cast<std::size_t>(open.back())];
            if (text.substr(lt + 2, p - lt - 2) != node.name) return std::nullopt;
            while (p < text.size() && is_space(text[p])) ++p;
            if (p >= text.size() || text[p] != '>') return std::nullopt;
            node.close_begin = lt;
            node.end = p + 1;
            open.pop_back();
            at = p + 1;
        } else {
            // 一份文档只有一个根元素。
            if (open.empty() && !doc.nodes_.empty()) return std::nullopt;
            if (open.size() >= kMaxDepth) return std::nullopt;
            std::size_t p = lt + 1;
            while (p < text.size() && is_name_char(text[p])) ++p;
            if (p == lt + 1) return std::nullopt;
            XmlNode node;
            node.name = text.substr(lt + 1, p - lt - 1);
            node.local = local_name(node.name);
            node.begin = lt;
            node.parent = open.empty() ? -1 : open.back();
            for (;;) {
                const auto before = p;
                while (p < text.size() && is_space(text[p])) ++p;
                if (p >= text.size()) return std::nullopt;
                if (text[p] == '>') {
                    ++p;
                    break;
                }
                if (text[p] == '/') {
                    if (p + 1 >= text.size() || text[p + 1] != '>') return std::nullopt;
                    node.self_closing = true;
                    p += 2;
                    break;
                }
                if (p == before) return std::nullopt; // 属性之间必须有空白
                XmlAttribute attribute;
                attribute.begin = p;
                while (p < text.size() && is_name_char(text[p])) ++p;
                if (p == attribute.begin) return std::nullopt;
                attribute.name = text.substr(attribute.begin, p - attribute.begin);
                while (p < text.size() && is_space(text[p])) ++p;
                if (p >= text.size() || text[p] != '=') return std::nullopt;
                ++p;
                while (p < text.size() && is_space(text[p])) ++p;
                if (p >= text.size() || (text[p] != '"' && text[p] != '\'')) return std::nullopt;
                const char quote = text[p];
                const auto close = text.find(quote, p + 1);
                if (close == std::string_view::npos) return std::nullopt;
                attribute.raw_value = text.substr(p + 1, close - p - 1);
                if (attribute.raw_value.find('<') != std::string_view::npos) return std::nullopt;
                attribute.end = close + 1;
                p = close + 1;
                node.attributes.push_back(attribute);
            }
            node.open_end = p;
            if (node.self_closing) {
                node.close_begin = p;
                node.end = p;
            }
            const int index = static_cast<int>(doc.nodes_.size());
            if (node.parent >= 0) {
                doc.nodes_[static_cast<std::size_t>(node.parent)].children.push_back(index);
            }
            const bool leaf = node.self_closing;
            doc.nodes_.push_back(std::move(node));
            if (!leaf) open.push_back(index);
            at = p;
        }
        if (at == std::string_view::npos) return std::nullopt;
    }
    if (!open.empty() || doc.nodes_.empty()) return std::nullopt;
    return doc;
}

int XmlDocument::child(int parent, std::string_view local) const {
    if (parent < 0) return -1;
    for (const int index : node(parent).children) {
        if (node(index).local == local) return index;
    }
    return -1;
}

// 节点按文档顺序编号,后代是紧跟在自己后面的一段连续编号。
int XmlDocument::descendant(int ancestor_index, std::string_view local) const {
    if (ancestor_index < 0) return -1;
    const auto end = node(ancestor_index).end;
    for (int i = ancestor_index + 1; i < static_cast<int>(nodes_.size()) && node(i).begin < end; ++i) {
        if (node(i).local == local) return i;
    }
    return -1;
}

std::vector<int> XmlDocument::children(int parent, std::string_view local) const {
    std::vector<int> out;
    if (parent < 0) return out;
    for (const int index : node(parent).children) {
        if (node(index).local == local) out.push_back(index);
    }
    return out;
}

std::vector<int> XmlDocument::descendants(int ancestor_index, std::string_view local) const {
    std::vector<int> out;
    if (ancestor_index < 0) return out;
    const auto end = node(ancestor_index).end;
    for (int i = ancestor_index + 1; i < static_cast<int>(nodes_.size()) && node(i).begin < end; ++i) {
        if (node(i).local == local) out.push_back(i);
    }
    return out;
}

int XmlDocument::ancestor(int index, std::string_view local) const {
    for (int i = index < 0 ? -1 : node(index).parent; i >= 0; i = node(i).parent) {
        if (node(i).local == local) return i;
    }
    return -1;
}

std::string_view XmlDocument::inner(int index) const {
    const auto& item = node(index);
    return std::string_view(*text_).substr(item.open_end, item.close_begin - item.open_end);
}

std::string XmlDocument::text_of(int index) const { return xml_unescape(inner(index)); }

std::optional<std::string> XmlDocument::prefix_for(int index, std::string_view uri) const {
    for (int i = index; i >= 0; i = node(i).parent) {
        for (const auto& attribute : node(i).attributes) {
            if (attribute.raw_value != uri) continue;
            if (attribute.name == "xmlns") return std::string{};
            if (attribute.name.rfind("xmlns:", 0) == 0) return std::string(attribute.name.substr(6));
        }
    }
    return std::nullopt;
}

std::string xml_unescape(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size();) {
        if (raw.compare(i, 9, "<![CDATA[") == 0) {
            const auto close = raw.find("]]>", i + 9);
            if (close == std::string_view::npos) break;
            out.append(raw.substr(i + 9, close - i - 9));
            i = close + 3;
            continue;
        }
        if (raw[i] != '&') {
            out += raw[i++];
            continue;
        }
        const auto semi = raw.find(';', i);
        if (semi == std::string_view::npos) {
            out += raw[i++];
            continue;
        }
        const auto name = raw.substr(i + 1, semi - i - 1);
        if (name == "amp") out += '&';
        else if (name == "lt") out += '<';
        else if (name == "gt") out += '>';
        else if (name == "quot") out += '"';
        else if (name == "apos") out += '\'';
        else if (name.size() > 1 && name[0] == '#') {
            const bool hex = name[1] == 'x' || name[1] == 'X';
            std::uint32_t cp = 0;
            bool ok = name.size() > (hex ? 2u : 1u);
            for (std::size_t k = hex ? 2 : 1; k < name.size() && ok; ++k) {
                const char c = name[k];
                const int digit = c >= '0' && c <= '9' ? c - '0'
                    : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10
                    : hex && c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                ok = digit >= 0 && cp < 0x110000;
                cp = cp * (hex ? 16u : 10u) + static_cast<std::uint32_t>(digit < 0 ? 0 : digit);
            }
            if (ok && cp < 0x110000) append_utf8(out, cp);
        } else {
            out.append(raw.substr(i, semi - i + 1)); // 不认识的实体原样留着
        }
        i = semi + 1;
    }
    return out;
}

std::string xml_escape_text(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        if (is_forbidden_control(c)) continue;
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else out += c;
    }
    return out;
}

std::string xml_escape_attribute(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        if (is_forbidden_control(c)) continue;
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else if (c == '\n') out += "&#10;";
        else if (c == '\r') out += "&#13;";
        else if (c == '\t') out += "&#9;";
        else out += c;
    }
    return out;
}

std::optional<std::string> apply_xml_edits(const std::string& text, std::vector<XmlEdit> edits) {
    // 起点相同的先放范围大的,这样里面的小修改会被识别成「落在里面」。
    std::stable_sort(edits.begin(), edits.end(), [](const XmlEdit& a, const XmlEdit& b) {
        return a.begin != b.begin ? a.begin < b.begin : a.end > b.end;
    });
    std::string out;
    out.reserve(text.size() + 256);
    std::size_t at = 0;      // 原文已经抄到哪
    std::size_t covered = 0; // 最近一次「替换掉非空范围」的终点
    for (const auto& edit : edits) {
        if (edit.begin > edit.end || edit.end > text.size()) return std::nullopt;
        if (edit.begin < covered) {
            if (edit.end <= covered) continue; // 整段都在被替换的范围里
            return std::nullopt;
        }
        out.append(text, at, edit.begin - at);
        out += edit.replacement;
        at = edit.end;
        if (edit.end > edit.begin) covered = edit.end;
    }
    out.append(text, at, text.size() - at);
    return out;
}

XmlEdit set_attribute_edit(const XmlNode& node, std::string_view name, std::string_view value) {
    const auto escaped = xml_escape_attribute(value);
    if (const auto* existing = node.attribute(name)) {
        return {existing->begin, existing->end, std::string(name) + "=\"" + escaped + "\""};
    }
    const auto at = node.begin + 1 + node.name.size();
    return {at, at, " " + std::string(name) + "=\"" + escaped + "\""};
}

XmlEdit remove_node_edit(const XmlNode& node) { return {node.begin, node.end, {}}; }

namespace {

struct MissingPrefix {
    int node = -1;
    std::string prefix;
};

constexpr std::string_view kDeclaration = "xmlns:";

std::string_view prefix_of(std::string_view name) {
    const auto colon = name.find(':');
    return colon == std::string_view::npos ? std::string_view{} : name.substr(0, colon);
}

// 每处缺失只报最外层的那个元素:补在它上面,里面的就都有了。
std::vector<MissingPrefix> missing_prefixes(const XmlDocument& doc) {
    const auto& nodes = doc.nodes();
    // scope[i]:离 i 最近、带声明的元素(含自己),顺着它往外跳,不用逐层翻属性。
    std::vector<int> scope(nodes.size(), -1);
    std::map<int, std::set<std::string_view>> declared;
    std::vector<MissingPrefix> out;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        const int index = static_cast<int>(i);
        if (node.parent >= 0) scope[i] = scope[static_cast<std::size_t>(node.parent)];
        for (const auto& attribute : node.attributes) {
            if (attribute.name.substr(0, kDeclaration.size()) != kDeclaration) continue;
            declared[index].insert(attribute.name.substr(kDeclaration.size()));
            scope[i] = index;
        }
        const auto need = [&nodes, &scope, &declared, &out, index](std::string_view prefix) {
            if (prefix.empty() || prefix == "xml" || prefix == "xmlns") return;
            for (int at = scope[static_cast<std::size_t>(index)]; at >= 0;) {
                if (declared[at].count(prefix)) return;
                const int parent = nodes[static_cast<std::size_t>(at)].parent;
                at = parent < 0 ? -1 : scope[static_cast<std::size_t>(parent)];
            }
            out.push_back({index, std::string(prefix)});
            declared[index].insert(prefix);
            scope[static_cast<std::size_t>(index)] = index;
        };
        need(prefix_of(node.name));
        for (const auto& attribute : node.attributes) need(prefix_of(attribute.name));
    }
    return out;
}

} // namespace

std::vector<std::string> undeclared_prefixes(const XmlDocument& doc) {
    std::vector<std::string> out;
    for (auto& item : missing_prefixes(doc)) out.push_back(std::move(item.prefix));
    return out;
}

std::string declare_prefixes(std::string xml) {
    const auto doc = XmlDocument::parse(xml);
    const auto missing = doc ? missing_prefixes(*doc) : std::vector<MissingPrefix>{};
    if (missing.empty()) return xml;
    std::map<std::string, std::string> meaning{
        {"a", "http://schemas.openxmlformats.org/drawingml/2006/main"},
        {"p", "http://schemas.openxmlformats.org/presentationml/2006/main"},
        {"r", "http://schemas.openxmlformats.org/officeDocument/2006/relationships"}};
    for (const auto& node : doc->nodes()) {
        for (const auto& attribute : node.attributes) {
            if (attribute.name.substr(0, kDeclaration.size()) != kDeclaration) continue;
            meaning[std::string(attribute.name.substr(kDeclaration.size()))] = xml_unescape(attribute.raw_value);
        }
    }
    std::vector<XmlEdit> edits;
    for (const auto& item : missing) {
        const auto found = meaning.find(item.prefix);
        if (found == meaning.end()) continue;
        edits.push_back(set_attribute_edit(doc->node(item.node), std::string(kDeclaration) + item.prefix, found->second));
    }
    return apply_xml_edits(xml, std::move(edits)).value_or(xml);
}

} // namespace acecode::slides

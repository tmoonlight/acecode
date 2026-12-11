#include "deck_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>

namespace acecode::slides {
namespace {

constexpr char kLineBreak = '\v';
constexpr std::size_t kMaxAlignedParagraphs = 2000;
constexpr int kMaxLevel = 8;

const std::vector<std::string_view> kRunOrder{
    "ln", "noFill", "solidFill", "gradFill", "blipFill", "pattFill", "grpFill", "effectLst", "effectDag", "highlight",
    "uLnTx", "uLn", "uFillTx", "uFill", "latin", "ea", "cs", "sym", "hlinkClick", "hlinkMouseOver", "rtl", "extLst"};

struct Piece {
    enum class Kind { Run, Break, Field, Other };
    Kind kind = Kind::Run;
    std::string properties; // 完整的 rPr 元素,没有就是空串
    std::string text;       // Break 是一个 U+000B;Other 没有文字
    std::string raw;        // 没动过时原样写回;空串表示要重新生成
};

struct Paragraph {
    std::string prefix;
    std::string open;        // 开始标签
    std::string properties;  // 完整的 pPr 元素
    std::string end_properties;
    std::vector<Piece> pieces;
    std::string raw;
    bool changed = false;

    int level() const;
    std::string text() const {
        std::string out;
        for (const auto& piece : pieces) out += piece.text;
        return out;
    }
    std::string line() const { return std::string(static_cast<std::size_t>(level()), '\t') + text(); }
};

int Paragraph::level() const {
    const auto doc = properties.empty() ? std::nullopt : XmlDocument::parse(properties);
    if (!doc) return 0;
    const auto value = doc->node(0).value("lvl");
    return value.size() == 1 && value[0] >= '0' && value[0] <= '8' ? value[0] - '0' : 0;
}

Paragraph read_paragraph(const XmlDocument& doc, int index) {
    const auto& node = doc.node(index);
    Paragraph out;
    out.prefix = name_prefix(node);
    out.raw = node_xml(doc, index);
    out.open = doc.text().substr(node.begin, node.open_end - node.begin);
    if (node.self_closing) out.open = out.open.substr(0, out.open.rfind('/')) + ">"; // 属性(可能有命名空间声明)要留着
    for (const int child : node.children) {
        const auto& item = doc.node(child);
        if (item.local == "pPr") {
            out.properties = node_xml(doc, child);
            continue;
        }
        if (item.local == "endParaRPr") {
            out.end_properties = node_xml(doc, child);
            continue;
        }
        Piece piece;
        piece.raw = node_xml(doc, child);
        piece.kind = item.local == "r" ? Piece::Kind::Run : item.local == "br" ? Piece::Kind::Break
            : item.local == "fld" ? Piece::Kind::Field : Piece::Kind::Other;
        if (const int properties = doc.child(child, "rPr"); properties >= 0) piece.properties = node_xml(doc, properties);
        if (piece.kind == Piece::Kind::Break) {
            piece.text = kLineBreak;
        } else if (piece.kind != Piece::Kind::Other) {
            if (const int text = doc.child(child, "t"); text >= 0) piece.text = doc.text_of(text);
        }
        out.pieces.push_back(std::move(piece));
    }
    return out;
}

std::string piece_xml(const Piece& piece, const std::string& prefix) {
    if (!piece.raw.empty()) return piece.raw;
    if (piece.kind == Piece::Kind::Break) return "<" + prefix + "br>" + piece.properties + "</" + prefix + "br>";
    return "<" + prefix + "r>" + piece.properties + "<" + prefix + "t>" + xml_escape_text(piece.text) +
           "</" + prefix + "t></" + prefix + "r>";
}

std::string paragraph_xml(const Paragraph& paragraph) {
    if (!paragraph.changed) return paragraph.raw;
    std::string out = paragraph.open + paragraph.properties;
    for (const auto& piece : paragraph.pieces) {
        if (piece.kind == Piece::Kind::Run && piece.text.empty() && piece.raw.empty()) continue;
        out += piece_xml(piece, paragraph.prefix);
    }
    return out + paragraph.end_properties + "</" + paragraph.prefix + "p>";
}

std::vector<int> paragraph_nodes(const XmlDocument& doc, int body) { return doc.children(body, "p"); }

// endParaRPr 与 rPr 的内容模型相同,空段落里打第一个字就用它的格式。
std::string run_properties_from_end(const std::string& end, const std::string& prefix) {
    if (end.empty()) return {};
    const auto doc = XmlDocument::parse(end);
    if (!doc) return {};
    const auto& node = doc->node(0);
    const std::string name = prefix + "rPr";
    std::string out = "<" + name + end.substr(1 + node.name.size(), node.open_end - 1 - node.name.size());
    if (!node.self_closing) out += std::string(doc->inner(0)) + "</" + name + ">";
    return out;
}

bool is_continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

// 紧挨着、格式相同的两截并成一截,免得改几次之后碎成很多段。
std::vector<Piece> merged(std::vector<Piece> pieces) {
    std::vector<Piece> out;
    for (auto& piece : pieces) {
        auto* last = out.empty() ? nullptr : &out.back();
        if (last && last->kind == Piece::Kind::Run && piece.kind == Piece::Kind::Run &&
            (last->raw.empty() || piece.raw.empty()) && last->properties == piece.properties) {
            last->text += piece.text;
            last->raw.clear();
            continue;
        }
        out.push_back(std::move(piece));
    }
    return out;
}

// 把 [begin, end) 换成 insert。新文字用被换掉那截的格式;纯插入时用前一截的,在开头则用后一截的。
// 范围里夹着认不出的内容(公式)时没法知道它该放哪边,返回 false。
bool replace_range(Paragraph& paragraph, std::size_t begin, std::size_t end, const std::string& insert) {
    std::vector<Piece> before;
    std::vector<Piece> after;
    std::optional<std::string> replaced_style;
    std::optional<std::string> before_style;
    std::optional<std::string> after_style;
    std::size_t at = 0;
    for (const auto& piece : paragraph.pieces) {
        const auto from = at;
        const auto to = at + piece.text.size();
        at = to;
        if (piece.text.empty()) {
            if (from > begin && from < end) {
                if (piece.kind == Piece::Kind::Other) return false;
                continue;
            }
            if (from <= begin && piece.kind == Piece::Kind::Run) before_style = piece.properties;
            (from <= begin ? before : after).push_back(piece);
            continue;
        }
        if (to <= begin) {
            before_style = piece.properties;
            before.push_back(piece);
            continue;
        }
        if (from >= end) {
            if (!after_style) after_style = piece.properties;
            after.push_back(piece);
            continue;
        }
        if (!replaced_style) replaced_style = piece.properties;
        if (begin > from) before.push_back({Piece::Kind::Run, piece.properties, piece.text.substr(0, begin - from), {}});
        if (end < to) after.push_back({Piece::Kind::Run, piece.properties, piece.text.substr(end - from), {}});
    }
    const auto style = replaced_style ? *replaced_style : before_style ? *before_style : after_style ? *after_style
        : run_properties_from_end(paragraph.end_properties, paragraph.prefix);
    for (std::size_t start = 0; start < insert.size();) {
        const auto stop = std::min(insert.find(kLineBreak, start), insert.size());
        if (stop > start) before.push_back({Piece::Kind::Run, style, insert.substr(start, stop - start), {}});
        if (stop < insert.size()) before.push_back({Piece::Kind::Break, style, std::string(1, kLineBreak), {}});
        start = stop + 1;
    }
    before.insert(before.end(), after.begin(), after.end());
    paragraph.pieces = merged(std::move(before));
    paragraph.changed = true;
    return true;
}

// 跟在 model 后面的新段落:格式相同、没有内容,也不带上它的超链接。
Paragraph blank_like(const Paragraph& model) {
    Paragraph out = model;
    auto style = run_properties_from_end(model.end_properties, model.prefix);
    for (const auto& piece : model.pieces) {
        if (piece.kind == Piece::Kind::Other) continue;
        style = piece.properties;
        break;
    }
    if (const auto doc = style.empty() ? std::nullopt : XmlDocument::parse(style)) {
        std::vector<XmlEdit> edits;
        for (const int child : doc->node(0).children) {
            const auto& node = doc->node(child);
            if (node.local == "hlinkClick" || node.local == "hlinkMouseOver") edits.push_back(remove_node_edit(node));
        }
        style = apply_xml_edits(style, std::move(edits)).value_or(style);
    }
    out.pieces = {{Piece::Kind::Run, style, {}, {}}};
    out.changed = true;
    return out;
}

bool set_paragraph_text(Paragraph& paragraph, const std::string& text) {
    const auto old = paragraph.text();
    if (old == text) return true;
    std::size_t head = 0;
    const auto shorter = std::min(old.size(), text.size());
    while (head < shorter && old[head] == text[head]) ++head;
    while (head > 0 && ((head < old.size() && is_continuation(old[head])) ||
                        (head < text.size() && is_continuation(text[head])))) --head;
    std::size_t tail = 0;
    while (tail < shorter - head && old[old.size() - 1 - tail] == text[text.size() - 1 - tail]) ++tail;
    while (tail > 0 && is_continuation(old[old.size() - tail])) --tail;
    return replace_range(paragraph, head, old.size() - tail, text.substr(head, text.size() - tail - head));
}

void set_level(Paragraph& paragraph, int level) {
    if (paragraph.level() == level) return;
    if (paragraph.properties.empty()) paragraph.properties = "<" + paragraph.prefix + "pPr/>";
    const auto doc = XmlDocument::parse(paragraph.properties);
    if (!doc) return;
    // 直接写在段落上的缩进会盖过级别自带的缩进,换级别时一起去掉。
    std::vector<XmlEdit> edits;
    for (const auto name : {"marL", "indent"}) {
        if (const auto* attribute = doc->node(0).attribute(name)) edits.push_back({attribute->begin, attribute->end, {}});
    }
    if (auto next = apply_xml_edits(paragraph.properties, std::move(edits))) paragraph.properties = std::move(*next);
    paragraph.properties = with_attribute(paragraph.properties, "lvl", std::to_string(level));
    paragraph.changed = true;
}

struct Line {
    int level = 0;
    std::string text;
    std::string whole;
};

std::vector<Line> split_lines(const std::string& text) {
    std::vector<Line> out;
    std::size_t at = 0;
    while (true) {
        const auto stop = std::min(text.find('\n', at), text.size());
        auto whole = text.substr(at, stop - at);
        if (!whole.empty() && whole.back() == '\r') whole.pop_back();
        const auto tabs = std::min(whole.find_first_not_of('\t'), whole.size());
        out.push_back({static_cast<int>(std::min<std::size_t>(tabs, kMaxLevel)), whole.substr(tabs), whole});
        if (stop == text.size()) return out;
        at = stop + 1;
    }
}

// 最长公共子序列:返回每个新段落对应的旧段落,没有就是 -1。
std::vector<int> align(const std::vector<std::string>& before, const std::vector<Line>& after) {
    std::vector<int> match(after.size(), -1);
    const auto rows = before.size();
    const auto columns = after.size();
    if (rows > kMaxAlignedParagraphs || columns > kMaxAlignedParagraphs) return match;
    std::vector<std::vector<std::uint16_t>> best(rows + 1, std::vector<std::uint16_t>(columns + 1, 0));
    for (std::size_t i = rows; i-- > 0;) {
        for (std::size_t j = columns; j-- > 0;) {
            best[i][j] = before[i] == after[j].whole ? static_cast<std::uint16_t>(best[i + 1][j + 1] + 1)
                                                     : std::max(best[i + 1][j], best[i][j + 1]);
        }
    }
    for (std::size_t i = 0, j = 0; i < rows && j < columns;) {
        if (before[i] == after[j].whole) match[j++] = static_cast<int>(i++);
        else if (best[i + 1][j] >= best[i][j + 1]) ++i;
        else ++j;
    }
    return match;
}

// ---- 中日韩文字的语言标记 ----
// PowerPoint 只看每截文字自己的 lang 决定用不用中日韩的断行规则(标点不放行首):
// 没有 lang 的中文会把逗号排到下一行开头;只在全文默认样式里写语言没有用(2026-12-11 用 PowerPoint 实测)。
// PowerPoint 自己写的每截文字都带 lang,所以缺 lang 的只会是别的程序(包括这里)写的。

struct Scripts {
    bool east_asian = false; // 汉字、假名、谚文,以及全角标点
    bool kana = false;
    bool hangul = false;
};

Scripts scripts_of(std::string_view text) {
    Scripts out;
    for (std::size_t at = 0; at < text.size();) {
        const auto lead = static_cast<unsigned char>(text[at]);
        const std::size_t length = lead < 0x80 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        if (length == 1 || at + length > text.size()) {
            at += 1;
            continue;
        }
        char32_t code = lead & (0xFF >> (length + 1));
        for (std::size_t i = 1; i < length; ++i) code = (code << 6) | (static_cast<unsigned char>(text[at + i]) & 0x3F);
        at += length;
        const bool kana = (code >= 0x3040 && code <= 0x30FF) || (code >= 0x31F0 && code <= 0x31FF) ||
                          (code >= 0xFF66 && code <= 0xFF9F);
        const bool hangul = (code >= 0x1100 && code <= 0x11FF) || (code >= 0x3130 && code <= 0x318F) ||
                            (code >= 0xA960 && code <= 0xA97F) || (code >= 0xAC00 && code <= 0xD7FF);
        const bool other = (code >= 0x2E80 && code <= 0x2FFF) || (code >= 0x3000 && code <= 0x303F) ||
                           (code >= 0x3100 && code <= 0x312F) || (code >= 0x3190 && code <= 0x31EF) ||
                           (code >= 0x3200 && code <= 0x4DBF) || (code >= 0x4E00 && code <= 0x9FFF) ||
                           (code >= 0xF900 && code <= 0xFAFF) || (code >= 0xFE30 && code <= 0xFE4F) ||
                           (code >= 0xFF00 && code <= 0xFFEF) || (code >= 0x20000 && code <= 0x3FFFF);
        out.kana = out.kana || kana;
        out.hangul = out.hangul || hangul;
        out.east_asian = out.east_asian || kana || hangul || other;
    }
    return out;
}

bool is_east_asian_language(std::string_view value) {
    if (value.size() < 2) return false;
    const auto lower = [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); };
    const std::string head{lower(value[0]), lower(value[1])};
    return (head == "zh" || head == "ja" || head == "ko") && (value.size() == 2 || value[2] == '-');
}

// 这个部件里已经用着的中日韩语言,出现最多的那个;没有就是空串。
std::string language_in_use(std::string_view part) {
    std::map<std::string, int> seen;
    for (const std::string_view key : {" lang=\"", " altLang=\""}) {
        for (auto at = part.find(key); at != std::string_view::npos; at = part.find(key, at + key.size())) {
            const auto begin = at + key.size();
            const auto end = part.find('"', begin);
            if (end == std::string_view::npos) break;
            const auto value = part.substr(begin, end - begin);
            if (is_east_asian_language(value)) ++seen[std::string(value)];
        }
    }
    const auto best = std::max_element(seen.begin(), seen.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    return best == seen.end() ? std::string{} : best->first;
}

// 一个部件里所有段落共用:部件里用着的语言只在第一次要用时找一遍。
class LanguageHint {
public:
    explicit LanguageHint(std::string_view part) : part_(part) {}
    std::string for_text(std::string_view text) {
        const auto scripts = scripts_of(text);
        if (!scripts.east_asian) return {};
        if (scripts.kana) return "ja-JP";
        if (!in_use_) in_use_ = language_in_use(part_);
        if (!in_use_->empty()) return *in_use_;
        return scripts.hangul ? "ko-KR" : "zh-CN";
    }

private:
    std::string_view part_;
    std::optional<std::string> in_use_;
};

// 改过的段落里有中日韩文字时,没有 lang 的每一截都标上;新写的一截原来标着西文语言而文字是中日韩的,也换过来
// (原来的语言放进 altLang)。没改过的段落一个字节都不动。
void tag_language(Paragraph& paragraph, LanguageHint& hint) {
    if (!paragraph.changed) return;
    const auto language = hint.for_text(paragraph.text());
    if (language.empty()) return;
    const auto tagged = [&paragraph, &language](std::string properties, std::string_view name, bool regenerated,
                                               std::string_view text) -> std::optional<std::string> {
        if (properties.empty()) properties = "<" + paragraph.prefix + std::string(name) + "/>";
        const auto doc = XmlDocument::parse(properties);
        if (!doc) return std::nullopt;
        const auto& node = doc->node(0);
        const auto* lang = node.attribute("lang");
        if (lang) {
            const auto current = node.value("lang");
            if (!regenerated || is_east_asian_language(current) || !scripts_of(text).east_asian) return std::nullopt;
            if (!node.attribute("altLang")) properties = with_attribute(properties, "altLang", current);
            return with_attribute(properties, "lang", language);
        }
        properties = with_attribute(properties, "lang", language);
        return node.attribute("altLang") ? properties : with_attribute(properties, "altLang", "en-US");
    };
    for (auto& piece : paragraph.pieces) {
        // 页码这类自动更新的文字原样留着(重新生成会变成普通文字)。
        if (piece.kind == Piece::Kind::Other || (piece.kind == Piece::Kind::Field && !piece.raw.empty())) continue;
        auto next = tagged(piece.properties, "rPr", piece.raw.empty(), piece.text);
        if (!next) continue;
        piece.properties = std::move(*next);
        piece.raw.clear();
    }
    if (!paragraph.end_properties.empty()) {
        if (auto next = tagged(paragraph.end_properties, "endParaRPr", false, {})) paragraph.end_properties = std::move(*next);
    }
    paragraph.pieces = merged(std::move(paragraph.pieces));
}

// 把原来的段落换成 paragraphs;段落之外的内容(bodyPr、lstStyle)不动。
std::string body_with_paragraphs(const XmlDocument& doc, int body, std::vector<Paragraph> paragraphs) {
    LanguageHint hint(doc.text());
    for (auto& paragraph : paragraphs) tag_language(paragraph, hint);
    const auto& node = doc.node(body);
    const auto nodes = paragraph_nodes(doc, body);
    const auto begin = nodes.empty() ? node.close_begin : doc.node(nodes.front()).begin;
    const auto end = nodes.empty() ? node.close_begin : doc.node(nodes.back()).end;
    std::string out = doc.text().substr(node.begin, begin - node.begin);
    for (const auto& paragraph : paragraphs) out += paragraph_xml(paragraph);
    return out + doc.text().substr(end, node.end - end);
}

std::vector<Paragraph> read_paragraphs(const XmlDocument& doc, int body) {
    std::vector<Paragraph> out;
    for (const int index : paragraph_nodes(doc, body)) out.push_back(read_paragraph(doc, index));
    return out;
}

std::string formatted_properties(std::string properties, const std::string& prefix, const TextFormat& format) {
    if (properties.empty()) properties = "<" + prefix + "rPr/>";
    if (format.bold) properties = with_attribute(properties, "b", *format.bold ? "1" : "0");
    if (format.italic) properties = with_attribute(properties, "i", *format.italic ? "1" : "0");
    if (format.underline) properties = with_attribute(properties, "u", *format.underline ? "sng" : "none");
    if (format.size) properties = with_attribute(properties, "sz", std::to_string(std::lround(*format.size * 100)));
    if (format.color) {
        properties = with_child(properties, kRunOrder, fill_kinds(), "solidFill", solid_fill(prefix, *format.color));
    }
    if (format.font) {
        for (const std::string_view kind : {"latin", "ea"}) {
            properties = with_child(properties, kRunOrder, {kind}, kind,
                "<" + prefix + std::string(kind) + " typeface=\"" + xml_escape_attribute(*format.font) + "\"/>");
        }
    }
    return properties;
}

// 把盖住 [begin, end) 的文字改成新格式,边界落在一截中间就切开。
void format_range(Paragraph& paragraph, std::size_t begin, std::size_t end, const TextFormat& format) {
    std::vector<Piece> next;
    std::size_t at = 0;
    for (auto& piece : paragraph.pieces) {
        const auto from = at;
        at += piece.text.size();
        if (piece.kind == Piece::Kind::Other || piece.text.empty() || at <= begin || from >= end) {
            next.push_back(std::move(piece));
            continue;
        }
        const auto head = begin > from ? begin - from : 0;
        const auto tail = std::min(piece.text.size(), end - from);
        const auto add = [&next, &piece, &paragraph, &format](std::size_t start, std::size_t stop, bool styled) {
            if (start >= stop) return;
            Piece part = piece;
            part.text = piece.text.substr(start, stop - start);
            if (styled) part.properties = formatted_properties(part.properties, paragraph.prefix, format);
            // 页码、日期这类自动更新的文字只换格式,不变成普通文字。
            if (piece.kind == Piece::Kind::Field && part.text.size() == piece.text.size() && styled) {
                const auto field = XmlDocument::parse(piece.raw);
                if (!field) return;
                const int old = field->child(0, "rPr");
                const auto at_start = field->node(0).open_end;
                const XmlEdit edit = old >= 0
                    ? XmlEdit{field->node(old).begin, field->node(old).end, part.properties}
                    : XmlEdit{at_start, at_start, part.properties};
                if (auto raw = apply_xml_edits(piece.raw, {edit})) part.raw = std::move(*raw);
            } else {
                if (part.kind == Piece::Kind::Field) part.kind = Piece::Kind::Run;
                part.raw.clear();
            }
            next.push_back(std::move(part));
        };
        add(0, head, false);
        add(head, tail, true);
        add(tail, piece.text.size(), false);
    }
    paragraph.pieces = std::move(next);
    paragraph.changed = true;
}

} // namespace

std::string name_prefix(const XmlNode& node) {
    return std::string(node.name.substr(0, node.name.size() - node.local.size()));
}

std::string node_xml(const XmlDocument& doc, int index) {
    const auto& node = doc.node(index);
    return doc.text().substr(node.begin, node.end - node.begin);
}

const std::vector<std::string_view>& fill_kinds() {
    static const std::vector<std::string_view> kinds{"noFill", "solidFill", "gradFill", "blipFill", "pattFill", "grpFill"};
    return kinds;
}

std::string solid_fill(const std::string& prefix, const std::string& rgb) {
    return "<" + prefix + "solidFill><" + prefix + "srgbClr val=\"" + rgb + "\"/></" + prefix + "solidFill>";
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

std::string body_text(const XmlDocument& doc, int body) {
    std::string out;
    bool first = true;
    for (const auto& paragraph : read_paragraphs(doc, body)) {
        if (!first) out += '\n';
        first = false;
        out += paragraph.line();
    }
    return out;
}

std::optional<std::string> body_with_text(const XmlDocument& doc, int body, const std::string& text, std::string* error) {
    auto before = read_paragraphs(doc, body);
    const auto after = split_lines(text);
    if (before.empty()) {
        Paragraph blank;
        blank.prefix = "a:";
        for (const int child : doc.node(body).children) blank.prefix = name_prefix(doc.node(child));
        blank.open = "<" + blank.prefix + "p>";
        blank.changed = true;
        before.push_back(std::move(blank));
    }
    std::vector<std::string> lines;
    for (const auto& paragraph : before) lines.push_back(paragraph.line());
    auto match = align(lines, after);
    // 两个对上的段落之间,剩下的新旧段落按先后配对改写。
    std::size_t next_old = 0;
    for (std::size_t j = 0; j < after.size(); ++j) {
        if (match[j] >= 0) {
            next_old = static_cast<std::size_t>(match[j]) + 1;
            continue;
        }
        std::size_t limit = before.size();
        for (std::size_t k = j + 1; k < after.size(); ++k) {
            if (match[k] < 0) continue;
            limit = static_cast<std::size_t>(match[k]);
            break;
        }
        if (next_old < limit) match[j] = static_cast<int>(next_old++);
    }
    std::vector<Paragraph> result;
    for (std::size_t j = 0; j < after.size(); ++j) {
        Paragraph paragraph;
        if (match[j] >= 0) {
            paragraph = before[static_cast<std::size_t>(match[j])];
        } else {
            paragraph = blank_like(result.empty() ? before.front() : result.back());
        }
        set_level(paragraph, after[j].level);
        if (!set_paragraph_text(paragraph, after[j].text)) {
            if (error) *error = "paragraph " + std::to_string(j + 1) + " contains an equation or another object and cannot be rewritten";
            return std::nullopt;
        }
        result.push_back(std::move(paragraph));
    }
    return body_with_paragraphs(doc, body, result);
}

std::optional<std::string> body_with_replacement(const XmlDocument& doc, int body, const std::string& find,
                                                 const std::string& replacement, int& count, std::string* error) {
    auto paragraphs = read_paragraphs(doc, body);
    for (auto& paragraph : paragraphs) {
        const auto text = paragraph.text();
        std::vector<std::size_t> hits;
        for (auto at = text.find(find); at != std::string::npos; at = text.find(find, at + find.size())) hits.push_back(at);
        for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
            if (!replace_range(paragraph, *it, *it + find.size(), replacement)) {
                if (error) *error = "the text to replace runs across an equation or another object";
                return std::nullopt;
            }
            ++count;
        }
    }
    return body_with_paragraphs(doc, body, paragraphs);
}

std::string body_with_format(const XmlDocument& doc, int body, const TextFormat& format,
                             const std::string& match, int& count) {
    auto paragraphs = read_paragraphs(doc, body);
    for (auto& paragraph : paragraphs) {
        const auto text = paragraph.text();
        std::vector<std::pair<std::size_t, std::size_t>> ranges;
        if (match.empty()) {
            ranges.emplace_back(0, text.size());
        } else {
            for (auto at = text.find(match); at != std::string::npos; at = text.find(match, at + match.size())) {
                ranges.emplace_back(at, at + match.size());
            }
        }
        if (ranges.empty()) continue;
        count += static_cast<int>(ranges.size());
        if (format.changes_runs()) {
            for (const auto& [begin, end] : ranges) {
                if (end > begin) format_range(paragraph, begin, end, format);
            }
            // 整段都改时,接着往下打的字也用新格式。
            if (match.empty()) {
                const auto name = paragraph.prefix + "endParaRPr";
                if (paragraph.end_properties.empty()) paragraph.end_properties = "<" + name + "/>";
                paragraph.end_properties = formatted_properties(paragraph.end_properties, paragraph.prefix, format);
                paragraph.changed = true;
            }
        }
        if (format.align) {
            if (paragraph.properties.empty()) paragraph.properties = "<" + paragraph.prefix + "pPr/>";
            paragraph.properties = with_attribute(paragraph.properties, "algn", *format.align);
            paragraph.changed = true;
        }
    }
    return body_with_paragraphs(doc, body, paragraphs);
}

std::optional<std::string> body_with_languages(const XmlDocument& doc, int body) {
    const auto unlabeled = [](const Piece& piece) {
        if (piece.kind == Piece::Kind::Other || (piece.kind == Piece::Kind::Field && !piece.raw.empty())) return false;
        const auto properties = piece.properties.empty() ? std::nullopt : XmlDocument::parse(piece.properties);
        return !properties || !properties->node(0).attribute("lang");
    };
    auto paragraphs = read_paragraphs(doc, body);
    bool any = false;
    for (auto& paragraph : paragraphs) {
        if (std::none_of(paragraph.pieces.begin(), paragraph.pieces.end(), unlabeled)) continue;
        if (!scripts_of(paragraph.text()).east_asian) continue;
        paragraph.changed = true;
        any = true;
    }
    if (!any) return std::nullopt;
    return body_with_paragraphs(doc, body, std::move(paragraphs));
}

std::string east_asian_language(std::string_view part, std::string_view text) {
    LanguageHint hint(part);
    return hint.for_text(text);
}

} // namespace acecode::slides

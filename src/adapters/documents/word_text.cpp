#include "word_text.hpp"

#include "ooxml/text_align.hpp"
#include "ooxml/xml_elements.hpp"

#include <algorithm>
#include <cmath>
#include <set>

namespace acecode::documents {
namespace {

constexpr char kLineBreak = '\v';
constexpr std::string_view kSplit = "<!--acecode:split-->"; // 要在这里分段;只在内存里出现

const std::vector<std::string_view> kRunOrder{
    "rStyle", "rFonts", "b", "bCs", "i", "iCs", "caps", "smallCaps", "strike", "dstrike", "outline", "shadow", "emboss",
    "imprint", "noProof", "snapToGrid", "vanish", "webHidden", "color", "spacing", "w", "kern", "position", "sz", "szCs",
    "highlight", "u", "effect", "bdr", "shd", "fitText", "vertAlign", "rtl", "cs", "em", "lang", "eastAsianLayout",
    "specVanish", "oMath", "rPrChange"};

const std::vector<std::string_view> kParagraphOrder{
    "pStyle", "keepNext", "keepLines", "pageBreakBefore", "framePr", "widowControl", "numPr", "suppressLineNumbers", "pBdr",
    "shd", "tabs", "suppressAutoHyphens", "kinsoku", "wordWrap", "overflowPunct", "topLinePunct", "autoSpaceDE",
    "autoSpaceDN", "bidi", "adjustRightInd", "snapToGrid", "spacing", "ind", "contextualSpacing", "mirrorIndents",
    "suppressOverlap", "jc", "textDirection", "textAlignment", "textboxTightWrap", "outlineLvl", "divId", "cnfStyle", "rPr",
    "sectPr", "pPrChange"};

bool one_of(std::string_view name, std::initializer_list<std::string_view> names) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

// ---- 读 ----

class LineReader {
public:
    LineReader(const XmlDocument& doc, FieldStack fields) : doc_(doc), fields_(std::move(fields)) {
        field_begin_.assign(fields_.size(), std::string::npos); // 上一段就开始了的域,这一段里没有起点
    }

    WordLine read(int paragraph) {
        for (auto i = static_cast<std::size_t>(paragraph) + 1; i < doc_.nodes().size(); ++i) {
            const auto& node = doc_.node(static_cast<int>(i));
            if (node.begin >= doc_.node(paragraph).end) break;
            if (one_of(node.local, {"ins", "del", "moveFrom", "moveTo"})) line_.revised = true;
        }
        for (const int child : doc_.node(paragraph).children) {
            if (doc_.node(child).local == "pPr") continue;
            top_ = child;
            inline_item(child, -1, {});
        }
        // 到段尾还没结束的域:它后面没有可以插字的位置。
        for (auto& atom : line_.atoms) if (atom.after == kPending) atom.after = std::string::npos;
        std::size_t at = 0;
        for (auto& atom : line_.atoms) {
            atom.begin = at;
            at += atom.text.size();
            line_.text += atom.text;
        }
        line_.fields_after = std::move(fields_);
        return std::move(line_);
    }

private:
    static constexpr std::size_t kPending = std::string::npos - 1;

    void add(WordAtom::Kind kind, int node, int run, int link, std::string text, const std::string& locked) {
        std::string reason = locked;
        std::size_t before = doc_.node(top_).begin;
        std::size_t after = doc_.node(top_).end;
        for (std::size_t i = 0; i < fields_.size(); ++i) {
            if (!fields_[i].in_result) return; // 域的指令,不显示
            if (!fields_[i].generated()) continue;
            if (reason.empty()) reason = "it is filled in automatically by Word (such as a table of contents, page number or date)";
        }
        if (!fields_.empty()) {
            before = field_begin_.front();
            after = kPending;
        }
        WordAtom atom;
        atom.kind = kind;
        atom.node = node;
        atom.run = run;
        atom.link = link;
        atom.text = std::move(text);
        atom.locked = std::move(reason);
        atom.before = before;
        atom.after = after;
        line_.atoms.push_back(std::move(atom));
    }

    void object(int node, int run, int link, const char* name) {
        add(WordAtom::Kind::Object, node, run, link, std::string("[[") + name + "]]",
            std::string("the ") + name + " has to stay where it is");
    }

    void field_char(int node) {
        const auto& item = doc_.node(node);
        const auto kind = item.value(name_prefix(item) + "fldCharType");
        if (kind == "begin") {
            fields_.emplace_back();
            field_begin_.push_back(doc_.node(top_).begin);
        } else if (kind == "separate") {
            if (!fields_.empty()) fields_.back().in_result = true;
        } else if (kind == "end" && !fields_.empty()) {
            fields_.pop_back();
            field_begin_.pop_back();
            if (!fields_.empty()) return;
            for (auto& atom : line_.atoms) if (atom.after == kPending) atom.after = doc_.node(top_).end;
        }
    }

    void run(int index, int link, const std::string& locked) {
        for (const int child : doc_.node(index).children) {
            const auto name = doc_.node(child).local;
            if (name == "t") {
                auto text = shown_text(doc_.text_of(child), doc_.node(child).value("xml:space"));
                // 原文件里的换行和制表符在 w:t 里只当空格显示。
                for (auto& c : text) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
                add(WordAtom::Kind::Text, child, index, link, std::move(text), locked);
            } else if (name == "noBreakHyphen") {
                add(WordAtom::Kind::Text, child, index, link, "\xE2\x80\x91", locked);
            } else if (name == "tab" || name == "ptab") {
                add(WordAtom::Kind::Tab, child, index, link, "\t", locked);
            } else if (name == "cr") {
                add(WordAtom::Kind::Break, child, index, link, std::string(1, kLineBreak), locked);
            } else if (name == "br") {
                const auto& item = doc_.node(child);
                const auto kind = item.value(name_prefix(item) + "type");
                if (kind == "page" || kind == "column") object(child, index, link, "page break");
                else add(WordAtom::Kind::Break, child, index, link, std::string(1, kLineBreak), locked);
            } else if (name == "fldChar") {
                field_char(child);
            } else if (name == "instrText") {
                if (!fields_.empty() && !fields_.back().in_result) fields_.back().instruction += doc_.text_of(child);
            } else if (one_of(name, {"drawing", "pict", "AlternateContent"})) {
                object(child, index, link, doc_.descendant(child, "txbxContent") >= 0 ? "text box" : "picture");
            } else if (name == "object") {
                object(child, index, link, "embedded object");
            } else if (name == "footnoteReference" || name == "endnoteReference") {
                object(child, index, link, "footnote");
            } else if (name == "sym") {
                object(child, index, link, "symbol");
            } else if (name == "ruby") {
                object(child, index, link, "ruby text");
            }
        }
    }

    void inline_item(int index, int link, std::string locked) {
        const auto name = doc_.node(index).local;
        if (name == "r") {
            run(index, link, locked);
            return;
        }
        if (one_of(name, {"del", "moveFrom"})) return; // 修订里删掉的内容,不显示也不碰
        if (one_of(name, {"oMath", "oMathPara"})) {
            object(index, -1, link, "equation");
            return;
        }
        if (name == "hyperlink") link = index;
        if (name == "fldSimple") {
            const auto& node = doc_.node(index);
            FieldFrame field;
            field.instruction = node.value(name_prefix(node) + "instr");
            if (field.generated()) locked = "it is filled in automatically by Word (such as a page number or date)";
        }
        if (name == "sdt") {
            const int properties = doc_.child(index, "sdtPr");
            const int lock = doc_.child(properties, "lock");
            const auto kind = lock < 0 ? std::string{} : doc_.node(lock).value(name_prefix(doc_.node(lock)) + "val");
            if (kind == "contentLocked" || kind == "sdtContentLocked") locked = "it is in a locked content control";
            else if (doc_.child(properties, "dataBinding") >= 0) locked = "it is linked to a document property";
        }
        for (const int child : doc_.node(index).children) inline_item(child, link, locked);
    }

    const XmlDocument& doc_;
    FieldStack fields_;
    std::vector<std::size_t> field_begin_;
    WordLine line_;
    int top_ = -1;
};

// ---- 写 ----

// 段落标记的格式用作文字格式:去掉只属于标记的修订记录。
std::string run_properties_from_mark(const XmlDocument& doc, int paragraph) {
    const int mark = doc.child(doc.child(paragraph, "pPr"), "rPr");
    if (mark < 0) return {};
    const auto xml = node_xml(doc, mark);
    const auto copy = XmlDocument::parse(xml);
    std::vector<XmlEdit> edits;
    for (const int child : copy->node(0).children) {
        const auto& node = copy->node(child);
        if (one_of(node.local, {"ins", "del", "moveFrom", "moveTo", "rPrChange"})) edits.push_back(remove_node_edit(node));
    }
    return apply_xml_edits(xml, std::move(edits)).value_or(std::string{});
}

// 接着写的文字用的格式:去掉链接样式和修订记录。
std::string plain_run_properties(const XmlDocument& doc, const WordLine& line, int paragraph, bool keep_link_style) {
    const WordAtom* model = nullptr;
    for (const auto& atom : line.atoms) {
        if (atom.run < 0 || atom.kind == WordAtom::Kind::Object) continue;
        if (!model || (model->link >= 0 && atom.link < 0)) model = &atom;
    }
    if (!model) return run_properties_from_mark(doc, paragraph);
    const int properties = doc.child(model->run, "rPr");
    if (properties < 0) return {};
    const auto xml = node_xml(doc, properties);
    const auto copy = XmlDocument::parse(xml);
    std::vector<XmlEdit> edits;
    for (const int child : copy->node(0).children) {
        const auto& node = copy->node(child);
        const bool link_style = !keep_link_style && model->link >= 0 && one_of(node.local, {"rStyle", "color", "u"});
        if (node.local == "rPrChange" || link_style) edits.push_back(remove_node_edit(node));
    }
    return apply_xml_edits(xml, std::move(edits)).value_or(std::string{});
}

struct Parsed {
    XmlDocument doc;
    std::string prefix;
    WordLine line;
};

std::optional<Parsed> parse_paragraph(const std::string& xml, const FieldStack& fields) {
    auto doc = XmlDocument::parse(xml);
    if (!doc) return std::nullopt;
    auto line = read_line(*doc, 0, fields);
    auto prefix = name_prefix(doc->node(0));
    return Parsed{std::move(*doc), std::move(prefix), std::move(line)};
}

// 自闭合的 <w:p/> 展开,后面才有地方放内容。
std::string opened(const std::string& xml) {
    const auto doc = XmlDocument::parse(xml);
    if (!doc || !doc->node(0).self_closing) return xml;
    return xml.substr(0, xml.rfind('/')) + "></" + std::string(doc->node(0).name) + ">";
}

std::string refusal(const WordAtom& atom) {
    return "\"" + atom.text.substr(0, 40) + "\" cannot be changed: " + atom.locked;
}

// 纯插入:尽量接在前一截文字后面(格式相同),不行就接在后一截前面,再不行单独加一截。
bool insertion_edit(const Parsed& in, std::size_t at, const std::string& insert, std::vector<XmlEdit>& edits, std::string& error) {
    const WordAtom* previous = nullptr;
    const WordAtom* next = nullptr;
    for (const auto& atom : in.line.atoms) {
        if (atom.begin < at && atom.end() > at) {
            if (!atom.locked.empty()) {
                error = refusal(atom);
                return false;
            }
            const auto text = atom.text.substr(0, at - atom.begin) + insert + atom.text.substr(at - atom.begin);
            const auto& node = in.doc.node(atom.node);
            edits.push_back({node.begin, node.end, run_content(in.prefix, text)});
            return true;
        }
        if (atom.end() == at && !atom.text.empty()) previous = &atom;
        if (atom.begin == at && !atom.text.empty() && !next) next = &atom;
    }
    const auto usable = [](const WordAtom* atom, const WordAtom* other) {
        if (!atom || atom->run < 0 || !atom->locked.empty()) return false;
        return atom->link < 0 || (other && other->link == atom->link); // 链接两头的新文字不算进链接
    };
    if (usable(previous, next)) {
        const auto& node = in.doc.node(previous->node);
        if (previous->kind == WordAtom::Kind::Text) {
            edits.push_back({node.begin, node.end, run_content(in.prefix, previous->text + insert)});
        } else {
            edits.push_back({node.end, node.end, run_content(in.prefix, insert)});
        }
        return true;
    }
    if (usable(next, previous)) {
        const auto& node = in.doc.node(next->node);
        if (next->kind == WordAtom::Kind::Text) {
            edits.push_back({node.begin, node.end, run_content(in.prefix, insert + next->text)});
        } else {
            edits.push_back({node.begin, node.begin, run_content(in.prefix, insert)});
        }
        return true;
    }
    const auto place = previous ? previous->after : next ? next->before : in.doc.node(0).close_begin;
    if (place == std::string::npos) {
        error = "this position is inside content that Word fills in automatically";
        return false;
    }
    edits.push_back({place, place, "<" + in.prefix + "r>" + plain_run_properties(in.doc, in.line, 0, false) +
                                       run_content(in.prefix, insert) + "</" + in.prefix + "r>"});
    return true;
}

// 把 [begin, end) 换成 insert,新文字用被换掉那截的格式。
std::optional<std::string> replace_range(const std::string& xml, const FieldStack& fields, std::size_t begin, std::size_t end,
                                         const std::string& insert, std::string& error) {
    const auto source = opened(xml);
    const auto in = parse_paragraph(source, fields);
    if (!in) {
        error = "the paragraph cannot be read";
        return std::nullopt;
    }
    if (in->line.revised) {
        error = kRevisedParagraph;
        return std::nullopt;
    }
    std::vector<XmlEdit> edits;
    if (begin == end) {
        if (insert.empty()) return source;
        if (!insertion_edit(*in, begin, insert, edits, error)) return std::nullopt;
    } else {
        bool placed = false;
        std::set<int> emptied;
        for (const auto& atom : in->line.atoms) {
            if (atom.end() <= begin || atom.begin >= end) continue;
            if (!atom.locked.empty()) {
                error = refusal(atom);
                return std::nullopt;
            }
            auto text = begin > atom.begin ? atom.text.substr(0, begin - atom.begin) : std::string{};
            if (!placed) text += insert;
            placed = true;
            if (end < atom.end()) text += atom.text.substr(end - atom.begin);
            const auto& node = in->doc.node(atom.node);
            edits.push_back({node.begin, node.end, run_content(in->prefix, text)});
            if (text.empty()) emptied.insert(atom.node);
        }
        // 内容全没了的 run 连壳一起去掉。
        for (const auto& atom : in->line.atoms) {
            if (atom.run < 0 || !emptied.count(atom.node)) continue;
            const auto& run = in->doc.node(atom.run);
            const bool hollow = std::all_of(run.children.begin(), run.children.end(), [&in, &emptied](int child) {
                return in->doc.node(child).local == "rPr" || emptied.count(child);
            });
            if (hollow && run.begin != edits.back().begin) edits.push_back(remove_node_edit(run));
        }
        // 同一个 run 可能被加了几次,重复的去掉。
        std::sort(edits.begin(), edits.end(), [](const XmlEdit& a, const XmlEdit& b) {
            return a.begin != b.begin ? a.begin < b.begin : a.end > b.end;
        });
        edits.erase(std::unique(edits.begin(), edits.end(), [](const XmlEdit& a, const XmlEdit& b) {
            return a.begin == b.begin && a.end == b.end;
        }), edits.end());
    }
    auto out = apply_xml_edits(source, std::move(edits));
    if (!out) error = "the paragraph has a structure that cannot be edited";
    return out;
}

std::string without_children(const std::string& element, std::initializer_list<std::string_view> names) {
    const auto doc = XmlDocument::parse(element);
    if (!doc) return element;
    std::vector<XmlEdit> edits;
    for (const int child : doc->node(0).children) {
        if (one_of(doc->node(child).local, names)) edits.push_back(remove_node_edit(doc->node(child)));
    }
    return edits.empty() ? element : apply_xml_edits(element, std::move(edits)).value_or(element);
}

// 段落开始标签去掉每段唯一的编号(w14:paraId 等),复制出来的段落不能与原来的重号。
std::string open_tag_without_ids(const XmlDocument& doc, int index) {
    const auto& node = doc.node(index);
    auto tag = doc.text().substr(node.begin, node.open_end - node.begin);
    for (auto it = node.attributes.rbegin(); it != node.attributes.rend(); ++it) {
        const auto colon = it->name.find(':');
        const auto local = colon == std::string_view::npos ? it->name : it->name.substr(colon + 1);
        if (local == "paraId" || local == "textId") tag.erase(it->begin - node.begin, it->end - it->begin);
    }
    if (node.self_closing) tag = tag.substr(0, tag.rfind('/')) + ">";
    return tag;
}

// 分节信息留给最后一段。复制段落属性时不带修订记录,也不带段落标记上的插入 / 删除标记。
std::string copied_properties(const XmlDocument& doc, int paragraph) {
    const int properties = doc.child(paragraph, "pPr");
    if (properties < 0) return {};
    auto xml = without_children(node_xml(doc, properties), {"sectPr", "pPrChange"});
    const auto copy = XmlDocument::parse(xml);
    const int mark = copy->child(0, "rPr");
    if (mark < 0) return xml;
    const auto& node = copy->node(mark);
    return apply_xml_edits(xml, {{node.begin, node.end, without_children(node_xml(*copy, mark),
        {"ins", "del", "moveFrom", "moveTo", "rPrChange"})}}).value_or(xml);
}


// 在记号处把段落分成几段:先把里面一层层的元素收尾,再原样重新打开。
std::vector<std::string> split_at_marks(std::string xml, const std::string& tail_style, std::string& error) {
    std::vector<std::string> out;
    while (true) {
        const auto at = xml.find(kSplit);
        if (at == std::string::npos) {
            out.push_back(std::move(xml));
            break;
        }
        const auto doc = XmlDocument::parse(xml);
        if (!doc) {
            error = "the paragraph cannot be split here";
            return {};
        }
        int inner = 0;
        for (std::size_t i = 0; i < doc->nodes().size(); ++i) {
            const auto& node = doc->node(static_cast<int>(i));
            if (node.open_end <= at && at < node.close_begin) inner = static_cast<int>(i);
        }
        std::string closing;
        std::string opening;
        for (int i = inner; i > 0; i = doc->node(i).parent) {
            const auto& node = doc->node(i);
            if (node.local == "sdt" || node.local == "sdtContent" || node.local == "fldSimple") {
                error = "a content control or field cannot be split into two paragraphs; use insert_paragraphs to add one after it";
                return {};
            }
            closing += "</" + std::string(node.name) + ">";
            auto open = xml.substr(node.begin, node.open_end - node.begin);
            if (node.local == "r") {
                if (const int properties = doc->child(i, "rPr"); properties >= 0) open += node_xml(*doc, properties);
            }
            opening = open + opening;
        }
        const auto& root = doc->node(0);
        const auto name = std::string(root.name);
        const int properties = doc->child(0, "pPr");
        auto head = xml.substr(0, at) + closing + "</" + name + ">";
        // 分节信息跟着最后一段走。
        if (properties >= 0 && doc->child(properties, "sectPr") >= 0) {
            const auto& node = doc->node(properties);
            head.replace(node.begin, node.end - node.begin, without_children(node_xml(*doc, properties), {"sectPr"}));
        }
        auto tail = open_tag_without_ids(*doc, 0) + (properties >= 0 ? node_xml(*doc, properties) : std::string{}) + opening +
                    xml.substr(at + kSplit.size());
        out.push_back(std::move(head));
        xml = std::move(tail);
    }
    // 标题末尾回车接着写的是正文:后面的段落里没有原来的文字时换成规定的下一段样式。
    if (!tail_style.empty()) {
        for (std::size_t i = 1; i < out.size(); ++i) out[i] = with_style(out[i], tail_style);
    }
    return out;
}

std::string formatted(std::string properties, const std::string& prefix, const WordFormat& format) {
    if (properties.empty()) properties = "<" + prefix + "rPr/>";
    const auto toggle = [&properties, &prefix](std::string_view name, bool on) {
        const std::string element(name);
        properties = with_child(properties, kRunOrder, {name}, name,
                                "<" + prefix + element + (on ? "/>" : " " + prefix + "val=\"0\"/>"));
    };
    const auto value = [&properties, &prefix](std::string_view name, const std::string& text) {
        properties = with_child(properties, kRunOrder, {name}, name,
                                "<" + prefix + std::string(name) + " " + prefix + "val=\"" + text + "\"/>");
    };
    if (format.bold) {
        toggle("b", *format.bold);
        toggle("bCs", *format.bold);
    }
    if (format.italic) {
        toggle("i", *format.italic);
        toggle("iCs", *format.italic);
    }
    if (format.strike) toggle("strike", *format.strike);
    if (format.underline) value("u", *format.underline ? "single" : "none");
    if (format.size) {
        const auto half_points = std::to_string(std::lround(*format.size * 2));
        value("sz", half_points);
        value("szCs", half_points);
    }
    if (format.color) value("color", *format.color);
    if (format.font) {
        std::string fonts = "<" + prefix + "rFonts";
        for (const auto* slot : {"ascii", "hAnsi", "eastAsia", "cs"}) {
            fonts += " " + prefix + slot + "=\"" + xml_escape_attribute(*format.font) + "\"";
        }
        properties = with_child(properties, kRunOrder, {"rFonts"}, "rFonts", fonts + "/>");
    }
    return properties;
}

// 盖住 [begin, end) 的那些 run 换格式,边界落在中间就把 run 切开。
std::string format_range(const std::string& xml, const FieldStack& fields, std::size_t begin, std::size_t end,
                         const WordFormat& format) {
    const auto in = parse_paragraph(xml, fields);
    if (!in) return xml;
    std::map<int, const WordAtom*> atoms;
    std::set<int> runs;
    for (const auto& atom : in->line.atoms) {
        if (atom.run < 0) continue;
        atoms[atom.node] = &atom;
        if (atom.end() > begin && atom.begin < end) runs.insert(atom.run);
    }
    std::vector<XmlEdit> edits;
    for (const int run : runs) {
        const auto& node = in->doc.node(run);
        const auto open = xml.substr(node.begin, node.open_end - node.begin);
        const auto close = "</" + std::string(node.name) + ">";
        const int old = in->doc.child(run, "rPr");
        const auto plain = old < 0 ? std::string{} : node_xml(in->doc, old);
        const auto styled = formatted(plain, in->prefix, format);
        std::string out;
        std::string content;
        bool styling = false;
        const auto flush = [&out, &content, &styling, &open, &close, &plain, &styled] {
            if (!content.empty()) out += open + (styling ? styled : plain) + content + close;
            content.clear();
        };
        const auto put = [&content, &styling, &flush](const std::string& piece, bool inside) {
            if (piece.empty()) return;
            if (inside != styling) flush();
            styling = inside;
            content += piece;
        };
        for (const int child : node.children) {
            if (child == old) continue;
            const auto found = atoms.find(child);
            if (found == atoms.end()) {
                put(node_xml(in->doc, child), styling);
                continue;
            }
            const auto& atom = *found->second;
            const bool touched = atom.end() > begin && atom.begin < end;
            if (!touched || (atom.begin >= begin && atom.end() <= end) || atom.kind != WordAtom::Kind::Text) {
                put(node_xml(in->doc, child), touched);
                continue;
            }
            const auto from = begin > atom.begin ? begin - atom.begin : 0;
            const auto to = std::min(atom.text.size(), end - atom.begin);
            put(run_content(in->prefix, atom.text.substr(0, from)), false);
            put(run_content(in->prefix, atom.text.substr(from, to - from)), true);
            put(run_content(in->prefix, atom.text.substr(to)), false);
        }
        flush();
        edits.push_back({node.begin, node.end, std::move(out)});
    }
    return apply_xml_edits(xml, std::move(edits)).value_or(xml);
}

// 换段落属性里的一个子元素;没有 pPr 就加一个。
std::string with_property(const std::string& paragraph, std::string_view name, const std::string& child) {
    const auto xml = opened(paragraph);
    const auto doc = XmlDocument::parse(xml);
    if (!doc) return paragraph;
    const auto prefix = name_prefix(doc->node(0));
    const int properties = doc->child(0, "pPr");
    const auto old = properties < 0 ? "<" + prefix + "pPr/>" : node_xml(*doc, properties);
    const auto next = with_child(old, kParagraphOrder, {name}, name, child);
    const auto at = doc->node(0).open_end;
    const XmlEdit edit = properties < 0 ? XmlEdit{at, at, next}
                                        : XmlEdit{doc->node(properties).begin, doc->node(properties).end, next};
    return apply_xml_edits(xml, {edit}).value_or(paragraph);
}

} // namespace

std::string run_content(const std::string& prefix, const std::string& text) {
    std::string out;
    for (std::size_t at = 0; at < text.size();) {
        const char c = text[at];
        if (c == '\t') out += "<" + prefix + "tab/>";
        else if (c == kLineBreak) out += "<" + prefix + "br/>";
        else if (c == '\n') out += kSplit;
        else {
            const auto stop = std::min(text.find_first_of("\t\v\n", at), text.size());
            out += "<" + prefix + "t xml:space=\"preserve\">" + xml_escape_text(text.substr(at, stop - at)) + "</" + prefix + "t>";
            at = stop;
            continue;
        }
        ++at;
    }
    return out;
}

const char* const kRevisedParagraph = "it has tracked changes; accept or reject them in Word first";

WordLine read_line(const XmlDocument& doc, int paragraph, FieldStack fields) {
    return LineReader(doc, std::move(fields)).read(paragraph);
}

std::vector<std::string> with_text(const std::string& paragraph, const FieldStack& fields, const std::string& text,
                                   const std::string& tail_style, std::string& error) {
    const auto in = parse_paragraph(paragraph, fields);
    if (!in) {
        error = "the paragraph cannot be read";
        return {};
    }
    const auto changes = text_changes(in->line.text, text);
    if (changes.empty()) return {paragraph};
    auto out = paragraph;
    // 从后往前换,前面的位置才不会变。
    for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
        auto next = replace_range(out, fields, it->begin, it->end, it->insert, error);
        if (!next) return {};
        out = std::move(*next);
    }
    // 原来的文字都在第一段里,后面全是新写的。空段落里只按了回车的不算。
    const auto& last = changes.back();
    const auto split = last.insert.find('\n');
    const bool appended = split != std::string::npos && last.end == in->line.text.size() && last.begin + split > 0 &&
        std::none_of(changes.begin(), changes.end() - 1, [](const auto& change) { return change.insert.find('\n') != std::string::npos; });
    return split_at_marks(std::move(out), appended ? tail_style : std::string{}, error);
}

std::optional<std::string> with_replacement(const std::string& paragraph, const FieldStack& fields, const std::string& find,
                                            const std::string& replacement, int& count, std::string& error) {
    const auto in = parse_paragraph(paragraph, fields);
    if (!in) return paragraph;
    std::vector<std::size_t> hits;
    const auto& text = in->line.text;
    for (auto at = text.find(find); at != std::string::npos; at = text.find(find, at + find.size())) hits.push_back(at);
    auto out = paragraph;
    // 从后往前换,前面的位置才不会变。
    for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
        auto next = replace_range(out, fields, *it, *it + find.size(), replacement, error);
        if (!next) return std::nullopt;
        out = std::move(*next);
        ++count;
    }
    return out;
}

std::string with_format(const std::string& paragraph, const FieldStack& fields, const WordFormat& format,
                        const std::string& match, int& count) {
    auto out = paragraph;
    const auto in = parse_paragraph(paragraph, fields);
    if (!in) return out;
    const auto& text = in->line.text;
    if (match.empty()) {
        ++count;
        return with_format_at(out, fields, format, 0, text.size());
    }
    for (auto at = text.find(match); at != std::string::npos; at = text.find(match, at + match.size())) {
        ++count;
        out = with_format_at(out, fields, format, at, at + match.size());
    }
    return out;
}

std::string with_format_at(const std::string& paragraph, const FieldStack& fields, const WordFormat& format, std::size_t begin, std::size_t end) {
    auto out = paragraph;
    const auto in = parse_paragraph(paragraph, fields);
    if (!in) return out;
    if (format.changes_runs()) {
        if (end > begin) out = format_range(out, fields, begin, end, format);
        if (begin == 0 && end >= in->line.text.size()) {
            // 整段都改时段落标记也跟着改,接着往下打的字才是新格式。
            const auto doc = XmlDocument::parse(out);
            const int mark = doc->child(doc->child(0, "pPr"), "rPr");
            out = with_property(out, "rPr", formatted(mark < 0 ? std::string{} : node_xml(*doc, mark), in->prefix, format));
        }
    }
    if (format.align) out = with_property(out, "jc", "<" + in->prefix + "jc " + in->prefix + "val=\"" + *format.align + "\"/>");
    return out;
}

std::string joined(const std::string& first, const std::string& second) {
    const auto doc = XmlDocument::parse(second);
    if (!doc || doc->node(0).self_closing) return first;
    const int properties = doc->child(0, "pPr");
    const auto from = properties < 0 ? doc->node(0).open_end : doc->node(properties).end;
    auto out = opened(first);
    return out.insert(out.rfind("</"), second.substr(from, doc->node(0).close_begin - from));
}

std::string with_style(const std::string& paragraph, const std::string& style_id) {
    const auto doc = XmlDocument::parse(paragraph);
    if (!doc) return paragraph;
    const auto prefix = name_prefix(doc->node(0));
    return with_property(paragraph, "pStyle", "<" + prefix + "pStyle " + prefix + "val=\"" + xml_escape_attribute(style_id) + "\"/>");
}

std::string with_marker(const std::string& paragraph, const FieldStack& fields, std::size_t at, bool opening, const std::string& marker) {
    const auto source = opened(paragraph);
    const auto in = parse_paragraph(source, fields);
    if (!in) return paragraph;
    const auto& doc = in->doc;
    const auto put = [&source](std::size_t place, const std::string& text) { return apply_xml_edits(source, {{place, place, text}}).value_or(source); };
    const WordAtom* target = nullptr;
    for (const auto& atom : in->line.atoms) {
        if (atom.text.empty() || (opening ? atom.end() <= at : atom.begin >= at)) continue;
        target = &atom;
        if (opening) break;
    }
    if (!target) {
        const int properties = doc.child(0, "pPr");
        return put(!opening ? doc.node(0).close_begin : properties < 0 ? doc.node(0).open_end : doc.node(properties).end, marker);
    }
    int holder = target->run >= 0 ? target->run : target->node;
    const int parent = doc.node(holder).parent;
    const bool in_link = parent > 0 && doc.node(parent).local == "hyperlink" && doc.node(parent).parent == 0;
    if (parent != 0 && !in_link) {
        // 在内容控件、修订这类包起来的内容里:标记放在它外面,不去拆它。
        while (doc.node(holder).parent != 0) holder = doc.node(holder).parent;
        return put(opening ? doc.node(holder).begin : doc.node(holder).end, marker);
    }
    if (target->run < 0) return put(opening ? doc.node(holder).begin : doc.node(holder).end, marker);
    const int properties = doc.child(target->run, "rPr");
    const auto reopen = "</" + std::string(doc.node(target->run).name) + ">" + marker + "<" + std::string(doc.node(target->run).name) + ">" +
                        (properties < 0 ? std::string{} : node_xml(doc, properties));
    const auto& node = doc.node(target->node);
    if (target->begin < at && at < target->end()) {
        const auto cut = at - target->begin;
        return apply_xml_edits(source, {{node.begin, node.end, run_content(in->prefix, target->text.substr(0, cut)) + reopen +
                                                                   run_content(in->prefix, target->text.substr(cut))}}).value_or(source);
    }
    // 正好在 run 的头上或末尾就放在它外面,不留下空的 run。
    const auto& items = doc.node(target->run).children;
    const auto place = std::find(items.begin(), items.end(), target->node);
    const bool edge = opening ? std::all_of(items.begin(), place, [&doc](int item) { return doc.node(item).local == "rPr"; }) : place + 1 == items.end();
    if (edge) return put(opening ? doc.node(target->run).begin : doc.node(target->run).end, marker);
    return put(opening ? node.begin : node.end, reopen);
}

std::string new_paragraph(const std::string& model, const std::string& style_id, const std::string& text) {
    const auto in = parse_paragraph(model, {});
    if (!in) return {};
    const auto& name = in->doc.node(0).name;
    const auto properties = style_id.empty() ? copied_properties(in->doc, 0)
        : "<" + in->prefix + "pPr><" + in->prefix + "pStyle " + in->prefix + "val=\"" + xml_escape_attribute(style_id) + "\"/></" +
              in->prefix + "pPr>";
    std::string run;
    if (!text.empty()) {
        run = "<" + in->prefix + "r>" + (style_id.empty() ? plain_run_properties(in->doc, in->line, 0, false) : std::string{}) +
              run_content(in->prefix, text) + "</" + in->prefix + "r>";
    }
    return "<" + std::string(name) + ">" + properties + run + "</" + std::string(name) + ">";
}

} // namespace acecode::documents

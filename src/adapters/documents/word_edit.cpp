#include "word_edit.hpp"

#include "ooxml/edit_params.hpp"
#include "ooxml/xml_elements.hpp"
#include "word_comments.hpp"
#include "word_read.hpp"
#include "word_styles.hpp"
#include "word_text.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace acecode::documents {
namespace {

using namespace ooxml::edit;
using Done = std::string; // 做了什么,一句英文

constexpr std::size_t kMaxReportBytes = 6 * 1024;

// 一个编了号的段落现在的样子。编号始终指修改之前的文件,所以增删都记在原来那段旁边。
struct Slot {
    std::vector<std::string> xml;     // 通常一个;分段后是几个
    std::vector<std::string> before;  // 插在它前面 / 后面的新段落
    std::vector<std::string> after;
    std::string kept;                 // 段落删掉后要留在原处的标记(跨段落的书签、批注范围)
    bool changed = false;
    bool deleted = false;
};

class WordEditor {
public:
    WordEditor(Package& package, WordDocument document, const std::string& author)
        : package_(package), document_(std::move(document)), comments_(package, document_, author) {}

    Done run(const json& edit) {
        if (!edit.is_object()) fail("each edit must be an object");
        const auto action = text_param(edit, "action");
        if (action == "set_text") return set_text(edit);
        if (action == "replace_text") return replace_text(edit);
        if (action == "insert_paragraphs") return insert_paragraphs(edit);
        if (action == "delete_paragraphs") return delete_paragraphs(edit);
        if (action == "join_paragraph") return join_paragraph(edit);
        if (action == "format") return format(edit);
        if (action == "set_style") return set_style(edit);
        if (action == "add_comment") return add_comment(edit);
        if (action == "reply_comment") {
            const auto id = comment_param(edit);
            comments_.reply(id, normalized(text_param(edit, "text")));
            return "comment " + id + ": reply added";
        }
        if (action == "resolve_comment") {
            const auto id = comment_param(edit);
            const bool resolved = flag_param(edit, "resolved").value_or(true);
            comments_.resolve(id, resolved);
            return "comment " + id + (resolved ? ": resolved" : ": reopened");
        }
        if (action == "delete_comment") {
            const auto id = comment_param(edit);
            comments_.remove(id);
            return "comment " + id + ": deleted";
        }
        fail("unknown action \"" + action + "\"");
    }

    // 把改动写回包里,返回改过的地方的新内容。
    std::string finish() {
        std::vector<XmlEdit> edits;
        std::vector<std::pair<std::size_t, std::size_t>> touched; // 新编号的范围
        std::size_t number = 0;
        for (std::size_t i = 0; i < document_.paragraphs.size(); ++i) {
            const auto found = slots_.find(i + 1);
            if (found == slots_.end()) {
                ++number;
                continue;
            }
            const auto& slot = found->second;
            const auto& node = document_.doc->node(document_.paragraphs[i].node);
            const auto start = number + 1;
            std::string out;
            for (const auto& xml : slot.before) out += xml;
            if (slot.deleted) out += slot.kept;
            else for (const auto& xml : slot.xml) out += xml;
            for (const auto& xml : slot.after) out += xml;
            number += slot.before.size() + slot.after.size() + (slot.deleted ? 0 : slot.xml.size());
            edits.push_back({node.begin, node.end, std::move(out)});
            touched.emplace_back(start, number);
        }
        auto next = apply_xml_edits(document_.doc->text(), std::move(edits));
        if (!next) fail("the change does not fit the document's structure");
        package_.write(document_.part, comments_.finish(std::move(*next)));
        return report(touched);
    }

private:
    std::size_t paragraph_param(const json& edit, const char* name) const {
        const auto value = whole_param(edit, name);
        const auto count = document_.paragraphs.size();
        if (value < 1 || static_cast<std::size_t>(value) > count) {
            fail("there is no paragraph " + std::to_string(value) + "; the document has " + std::to_string(count));
        }
        return static_cast<std::size_t>(value);
    }

    std::pair<std::size_t, std::size_t> range_param(const json& edit) const {
        const auto first = paragraph_param(edit, "paragraph");
        const auto last = present(edit, "to") ? paragraph_param(edit, "to") : first;
        if (last < first) fail("to must not be before paragraph");
        return {first, last};
    }

    Slot& slot(std::size_t number) {
        auto& out = slots_[number];
        if (out.xml.empty()) out.xml.push_back(node_xml(*document_.doc, info(number).node));
        return out;
    }

    Slot& live_slot(std::size_t number) {
        auto& out = slot(number);
        if (out.deleted) fail(name(number) + " was deleted by an earlier edit");
        return out;
    }

    const WordParagraph& info(std::size_t number) const { return document_.paragraphs[number - 1]; }
    static std::string name(std::size_t number) { return "paragraph " + std::to_string(number); }
    static std::string names(std::size_t first, std::size_t last) {
        return first == last ? name(first) : "paragraphs " + std::to_string(first) + "-" + std::to_string(last);
    }

    // 标题这类样式规定了下一段用什么样式;没有规定或就是它自己时返回空串。
    std::string following_style(const std::string& paragraph) const {
        const auto doc = XmlDocument::parse(paragraph);
        const auto* style = doc ? document_.style_by_id(paragraph_style(*doc, 0)) : nullptr;
        return style ? style->next : std::string{};
    }

    Done set_text(const json& edit) {
        const auto number = paragraph_param(edit, "paragraph");
        auto& target = live_slot(number);
        if (target.xml.size() > 1) fail(name(number) + " was already split by an earlier edit");
        std::string error;
        auto next = with_text(target.xml.front(), info(number).fields, normalized(text_param(edit, "text")),
                              following_style(target.xml.front()), error);
        if (next.empty()) fail(name(number) + ": " + error);
        const auto count = next.size();
        target.xml = std::move(next);
        return name(number) + ": text set" + (count > 1 ? ", now " + std::to_string(count) + " paragraphs" : "");
    }

    Done replace_text(const json& edit) {
        const auto find = text_param(edit, "find");
        const auto replacement = normalized(text_param(edit, "replace"));
        if (find.empty()) fail("find must not be empty");
        if (find.find('\n') != std::string::npos || replacement.find('\n') != std::string::npos) {
            fail("find and replace work within one paragraph; use set_text to split a paragraph");
        }
        std::pair<std::size_t, std::size_t> range{1, document_.paragraphs.size()};
        if (present(edit, "paragraph")) range = range_param(edit);
        int count = 0;
        for (auto number = range.first; number <= range.second; ++number) {
            const auto known = slots_.find(number);
            if (known != slots_.end() && known->second.deleted) continue;
            const auto source = known == slots_.end() ? std::vector<std::string>{node_xml(*document_.doc, info(number).node)}
                                                      : known->second.xml;
            const int before = count;
            std::vector<std::string> next;
            for (const auto& xml : source) {
                std::string error;
                auto changed = with_replacement(xml, info(number).fields, find, replacement, count, error);
                if (!changed) fail(name(number) + ": " + error);
                next.push_back(std::move(*changed));
            }
            if (count != before) slot(number).xml = std::move(next);
        }
        if (!count) fail("\"" + find + "\" was not found");
        return "replaced " + std::to_string(count) + (count == 1 ? " occurrence" : " occurrences");
    }

    Done insert_paragraphs(const json& edit) {
        const bool has_after = present(edit, "after");
        if (has_after == present(edit, "before")) fail("give either after or before, a paragraph number");
        const auto number = paragraph_param(edit, has_after ? "after" : "before");
        const auto text = normalized(text_param(edit, "text"));
        auto& target = slot(number);
        const auto& start = info(number).fields;
        const auto line = has_after ? read_line(*document_.doc, info(number).node, start) : WordLine{};
        const auto& open_fields = has_after ? line.fields_after : start;
        if (std::any_of(open_fields.begin(), open_fields.end(), [](const FieldFrame& field) { return field.generated(); })) {
            fail(name(number) + " is inside content that Word generates, such as a table of contents");
        }
        std::string style;
        if (const auto wanted = optional_text(edit, "style"); !wanted.empty()) style = style_param(wanted);
        else if (has_after) style = following_style(target.xml.back());
        // 接在前一次插入的后面时,格式照那次的来。
        const auto model = has_after && !target.after.empty() ? target.after.back() : target.xml.back();
        auto& list = has_after ? target.after : target.before;
        std::size_t count = 0;
        for (std::size_t at = 0; at <= text.size();) {
            const auto stop = std::min(text.find('\n', at), text.size());
            list.push_back(new_paragraph(model, style, text.substr(at, stop - at)));
            ++count;
            at = stop + 1;
        }
        return "inserted " + std::to_string(count) + (count == 1 ? " paragraph " : " paragraphs ") +
               (has_after ? "after " : "before ") + name(number);
    }

    Done delete_paragraphs(const json& edit) {
        const auto [first, last] = range_param(edit);
        for (auto number = first; number <= last; ++number) {
            auto& target = live_slot(number);
            target.deleted = true;
            target.kept = crossing_markers(info(number).node);
        }
        for (auto number = first; number <= last; ++number) check_deletable(number);
        return names(first, last) + ": deleted";
    }

    // 接到前一段末尾,各自的文字格式不变。前一段是空的就去掉那一段,留下这一段的样式。
    Done join_paragraph(const json& edit) {
        const auto number = paragraph_param(edit, "paragraph");
        auto& target = live_slot(number);
        auto previous = number - 1;
        while (previous && slot(previous).deleted) --previous;
        const auto& doc = *document_.doc;
        const int node = info(number).node;
        if (!previous || doc.node(info(previous).node).parent != doc.node(node).parent || blocks_between(info(previous).node, node)) {
            fail(name(number) + " has no paragraph right before it to join");
        }
        auto& into = slot(previous);
        if (!into.after.empty() || !target.before.empty()) fail(name(number) + " cannot be joined after inserting text in front of it");
        for (const auto each : {previous, number}) {
            if (doc.child(doc.child(info(each).node, "pPr"), "sectPr") >= 0) fail(name(each) + " ends a section and cannot be joined");
        }
        const auto line = read_line(doc, info(previous).node, info(previous).fields);
        if (line.revised || read_line(doc, node, info(number).fields).revised) fail(name(number) + " cannot be joined: " + kRevisedParagraph);
        const auto last = XmlDocument::parse(into.xml.back());
        if (last && read_line(*last, 0, {}).atoms.empty() && line.fields_after.size() == info(previous).fields.size()) {
            if (into.xml.size() == 1) {
                into.deleted = true;
                into.kept = crossing_markers(info(previous).node);
            } else {
                into.xml.pop_back();
            }
        } else {
            into.xml.back() = joined(into.xml.back(), target.xml.front());
            into.xml.insert(into.xml.end(), target.xml.begin() + 1, target.xml.end());
            into.after = std::move(target.after);
            target.after.clear();
            target.deleted = true;
        }
        return name(number) + ": joined to " + name(previous);
    }

    Done format(const json& edit) {
        const auto [first, last] = range_param(edit);
        WordFormat style;
        style.bold = flag_param(edit, "bold");
        style.italic = flag_param(edit, "italic");
        style.underline = flag_param(edit, "underline");
        style.strike = flag_param(edit, "strike");
        if (present(edit, "size")) {
            style.size = number_param(edit, "size");
            if (*style.size < 1 || *style.size > 1638) fail("size must be between 1 and 1638 points");
        }
        if (present(edit, "color")) style.color = color_param(edit, "color");
        if (present(edit, "font")) style.font = text_param(edit, "font");
        if (present(edit, "align")) {
            static const std::map<std::string, std::string> known{{"left", "left"}, {"center", "center"}, {"right", "right"}, {"justify", "both"}};
            const auto found = known.find(text_param(edit, "align"));
            if (found == known.end()) fail("align must be left, center, right or justify");
            style.align = found->second;
        }
        if (style.empty()) fail("format needs at least one of bold, italic, underline, strike, size, color, font, align");
        const auto match = optional_text(edit, "match");
        if (!match.empty() && present(edit, "start")) {
            // 网页选中的那一处,可以跨段落。
            const auto place = find_text(edit, first, last);
            for (auto at = place.from; at <= place.to; ++at) {
                const auto& piece = place.pieces[at];
                *piece.xml = with_format_at(*piece.xml, info(piece.number).fields, style, at == place.from ? place.begin : 0,
                                            at == place.to ? place.end : std::string::npos);
            }
            return names(first, last) + ": formatted";
        }
        int count = 0;
        for (auto number = first; number <= last; ++number) {
            for (auto& xml : live_slot(number).xml) xml = with_format(xml, info(number).fields, style, match, count);
        }
        if (!match.empty() && !count) fail("\"" + match + "\" was not found in " + names(first, last));
        return names(first, last) + ": formatted";
    }

    Done set_style(const json& edit) {
        const auto [first, last] = range_param(edit);
        const auto style = style_param(text_param(edit, "style"));
        for (auto number = first; number <= last; ++number) {
            for (auto& xml : live_slot(number).xml) xml = with_style(xml, style);
        }
        return names(first, last) + ": style " + document_.style_by_id(style)->name;
    }

    static std::string comment_param(const json& edit) {
        if (present(edit, "comment") && edit["comment"].is_number_integer()) return std::to_string(whole_param(edit, "comment"));
        return text_param(edit, "comment");
    }

    // 几段里的一处文字:从第 from 截的第 begin 个字节到第 to 截的第 end 个字节。没有拆开的段落就是一截。
    struct Place {
        struct Piece {
            std::size_t number = 0;
            std::string* xml = nullptr;
        };
        std::vector<Piece> pieces;
        std::size_t from = 0;
        std::size_t begin = 0;
        std::size_t to = 0;
        std::size_t end = std::string::npos;
    };

    // match 不给时是全部。给了就要在这几段里只找得到一处:空白不比,可以跨段落。
    // start 是网页给的:选中的文字从第一段的第几个看得见的字开始,相同的文字有几处时靠它认出是哪一处。
    Place find_text(const json& edit, std::size_t first, std::size_t last) {
        struct Character {
            char32_t code = 0;
            std::size_t piece = 0;
            std::size_t begin = 0;
            std::size_t end = 0;
        };
        Place out;
        std::vector<Character> characters;
        for (auto number = first; number <= last; ++number) {
            for (auto& xml : live_slot(number).xml) {
                const auto doc = XmlDocument::parse(xml);
                if (!doc) fail(name(number) + " cannot be read");
                for (const auto& atom : read_line(*doc, 0, info(number).fields).atoms) {
                    if (atom.kind == WordAtom::Kind::Object) continue;
                    for (const auto& item : visible_characters(atom.text)) {
                        characters.push_back({item.code, out.pieces.size(), atom.begin + item.begin, atom.begin + item.end});
                    }
                }
                out.pieces.push_back({number, &xml});
            }
        }
        const auto match = optional_text(edit, "match");
        const auto wanted = visible_characters(match);
        out.to = out.pieces.size() - 1;
        if (!match.empty()) {
            if (wanted.empty()) fail("match must contain visible text");
            std::vector<std::size_t> hits;
            for (std::size_t at = 0; at + wanted.size() <= characters.size(); ++at) {
                if (std::equal(wanted.begin(), wanted.end(), characters.begin() + static_cast<std::ptrdiff_t>(at),
                               [](const VisibleCharacter& a, const Character& b) { return a.code == b.code; })) hits.push_back(at);
            }
            if (hits.empty()) fail("\"" + match + "\" was not found in " + names(first, last));
            if (hits.size() > 1 && present(edit, "start")) {
                const auto start = whole_param(edit, "start");
                int units = 0;
                std::size_t counted = 0;
                hits.erase(std::remove_if(hits.begin(), hits.end(), [&](std::size_t hit) {
                    for (; counted < hit; ++counted) units += characters[counted].code > 0xFFFF ? 2 : 1;
                    return units != start;
                }), hits.end());
            }
            if (hits.size() != 1) fail("\"" + match + "\" appears more than once in " + names(first, last) + "; give a longer match");
            const auto& from = characters[hits.front()];
            const auto& to = characters[hits.front() + wanted.size() - 1];
            out.from = from.piece;
            out.begin = from.begin;
            out.to = to.piece;
            out.end = to.end;
        }
        return out;
    }

    Done add_comment(const json& edit) {
        const auto [first, last] = range_param(edit);
        const auto place = find_text(edit, first, last);
        const auto added = comments_.add(normalized(text_param(edit, "text")));
        const auto& end = place.pieces[place.to];
        *end.xml = with_marker(*end.xml, info(end.number).fields, place.end, false, added.end);
        const auto& start = place.pieces[place.from];
        *start.xml = with_marker(*start.xml, info(start.number).fields, place.begin, true, added.start);
        return names(first, last) + ": comment " + added.id + " added";
    }

    std::string style_param(const std::string& name) {
        auto id = ensure_style(package_, document_, name);
        if (!id.empty()) return id;
        std::string known;
        for (const auto& style : document_.styles) known += (known.empty() ? "" : ", ") + style.name;
        fail("there is no paragraph style \"" + name + "\"; this document has " + known + ", and heading 1 to 6 and Title can be added");
    }

    static std::string normalized(std::string text) {
        std::string out;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '\r') {
                if (i + 1 >= text.size() || text[i + 1] != '\n') out += '\n';
                continue;
            }
            out += text[i];
        }
        return out;
    }

    // 书签和批注的起止标记可能一头在这段、一头在别处;删段落时没成对的那头要留在原处。
    std::string crossing_markers(int paragraph) const {
        const auto& doc = *document_.doc;
        std::string out;
        for (const auto& [open, close] : {std::pair{"bookmarkStart", "bookmarkEnd"}, std::pair{"commentRangeStart", "commentRangeEnd"}}) {
            std::map<std::string, std::vector<int>> seen;
            for (const auto* kind : {open, close}) {
                for (const int node : doc.descendants(paragraph, kind)) {
                    seen[doc.node(node).value(name_prefix(doc.node(node)) + "id")].push_back(node);
                }
            }
            for (const auto& [id, nodes] : seen) if (nodes.size() == 1) out += node_xml(doc, nodes.front());
        }
        return out;
    }

    // 两个同级段落之间隔着表格或别的整块内容。
    bool blocks_between(int first, int second) const {
        const auto& doc = *document_.doc;
        const auto& siblings = doc.node(doc.node(first).parent).children;
        const auto from = std::find(siblings.begin(), siblings.end(), first);
        return std::any_of(from, std::find(from, siblings.end(), second), [&doc](int node) {
            return doc.node(node).local == "tbl" || doc.node(node).local == "sdt";
        });
    }

    void check_deletable(std::size_t number) const {
        const auto& doc = *document_.doc;
        const int node = info(number).node;
        if (doc.child(doc.child(node, "pPr"), "sectPr") >= 0) {
            fail(name(number) + " ends a section; clear its text with set_text instead of deleting it");
        }
        const auto line = read_line(doc, node, info(number).fields);
        if (line.revised) fail(name(number) + " cannot be deleted: " + kRevisedParagraph);
        if (line.fields_after.size() != info(number).fields.size()) {
            fail(name(number) + " holds one end of a field such as a table of contents and cannot be deleted on its own");
        }
        // 单元格、正文都必须以一个段落收尾,否则 Word 打不开。
        const int parent = doc.node(node).parent;
        int block = parent;
        while (block >= 0 && doc.node(block).local != "tc" && doc.node(block).local != "body") block = doc.node(block).parent;
        const auto& children = doc.node(parent).children;
        bool closes = false;
        for (auto it = children.rbegin(); it != children.rend(); ++it) {
            const auto local = doc.node(*it).local;
            if (local == "p") {
                closes = !is_deleted(*it) || inserted_near(*it);
                break;
            }
            if (local == "tbl" || local == "sdt") break;
        }
        if (!closes) {
            fail(name(number) + (doc.node(block).local == "tc" ? " is the last one in its table cell" : " has to stay because nothing else follows") +
                 "; clear its text with set_text instead of deleting it");
        }
    }

    const Slot* slot_of_node(int node) const {
        const auto found = std::lower_bound(document_.paragraphs.begin(), document_.paragraphs.end(), node,
            [](const WordParagraph& paragraph, int wanted) { return paragraph.node < wanted; });
        if (found == document_.paragraphs.end() || found->node != node) return nullptr;
        const auto known = slots_.find(static_cast<std::size_t>(found - document_.paragraphs.begin()) + 1);
        return known == slots_.end() ? nullptr : &known->second;
    }
    bool is_deleted(int node) const {
        const auto* slot = slot_of_node(node);
        return slot && slot->deleted;
    }
    bool inserted_near(int node) const {
        const auto* slot = slot_of_node(node);
        return slot && !(slot->before.empty() && slot->after.empty());
    }

    std::string report(const std::vector<std::pair<std::size_t, std::size_t>>& touched) const {
        const auto now = load_word(package_, nullptr);
        if (!now) fail("the document cannot be read after the change");
        std::string out;
        std::size_t shown = 0;
        for (const auto& [first, last] : touched) {
            const auto from = std::max(first, shown + 1);
            if (last < from) continue;
            if (out.size() > kMaxReportBytes) return out + "(more changed paragraphs are not listed)\n";
            out += describe_word(package_, *now, from, last, kMaxReportBytes);
            shown = last;
        }
        return out;
    }

    Package& package_;
    WordDocument document_;
    std::map<std::size_t, Slot> slots_;
    WordCommentEditor comments_;
};

} // namespace

DocumentEditResult apply_word_edits(Package& package, const json& edits, const DocumentEditOptions& options) {
    DocumentEditResult result;
    if (!edits.is_array() || edits.empty()) {
        result.error = "edits must be a non-empty list";
        return result;
    }
    auto document = load_word(package, &result.error);
    if (!document) return result;
    const auto settings = word_settings(package, *document);
    const bool comments_only = std::all_of(edits.begin(), edits.end(), [](const json& edit) {
        const auto action = edit.is_object() && edit.contains("action") && edit["action"].is_string() ? edit["action"].get<std::string>() : "";
        return action.size() > 8 && action.compare(action.size() - 8, 8, "_comment") == 0;
    });
    if (!settings.protection.empty() && !(comments_only && settings.protection == "comments")) {
        result.error = "editing of this document is restricted; turn off Restrict Editing in Word first";
        return result;
    }
    if (settings.track_changes && !comments_only) result.warnings.push_back("Track Changes is on in this document, but these edits are not marked as tracked changes");
    WordEditor editor(package, std::move(*document), options.author);
    std::size_t at = 0;
    try {
        for (; at < edits.size(); ++at) result.done.push_back(editor.run(edits[at]));
        result.after = editor.finish();
    } catch (const EditError& problem) {
        result.error = (at < edits.size() ? "edit " + std::to_string(at + 1) + ": " : std::string{}) + problem.message;
        return result;
    }
    result.ok = true;
    return result;
}

json word_edit_schema() {
    const auto field = [](const char* type, const char* description) { return json{{"type", type}, {"description", description}}; };
    const auto plain = [](const char* type) { return json{{"type", type}}; };
    json properties = json::object();
    properties["action"] = {{"type", "string"}, {"enum", {"set_text", "replace_text", "insert_paragraphs", "delete_paragraphs", "join_paragraph", "format",
                                                       "set_style", "add_comment", "reply_comment", "resolve_comment", "delete_comment"}}};
    properties["paragraph"] = field("integer", "Paragraph number from docx_read. replace_text covers the whole document without it; "
                                               "join_paragraph moves it to the end of the one before.");
    properties["to"] = field("integer", "Last paragraph when an edit covers several.");
    properties["after"] = field("integer", "insert_paragraphs: the paragraph to insert after; or use before.");
    properties["before"] = plain("integer");
    properties["text"] = field("string", "set_text: the whole new text of the paragraph; unchanged words keep their formatting, keep marks like "
                                         "[[picture]] in place. Each line becomes a paragraph; U+000B is a line break inside one. For comments: what the comment says.");
    properties["find"] = plain("string");
    properties["replace"] = plain("string");
    properties["match"] = field("string", "format, add_comment: only this text inside the paragraph.");
    properties["comment"] = field("string", "Comment number from docx_read.");
    properties["resolved"] = field("boolean", "resolve_comment: false reopens it.");
    properties["style"] = field("string", "Paragraph style name such as \"heading 1\".");
    for (const auto* name : {"bold", "italic", "underline", "strike"}) properties[name] = plain("boolean");
    properties["size"] = field("number", "Points.");
    properties["color"] = field("string", "#RRGGBB.");
    properties["font"] = plain("string");
    properties["align"] = {{"type", "string"}, {"enum", {"left", "center", "right", "justify"}}};
    json item = plain("object");
    item["properties"] = std::move(properties);
    item["required"] = json::array({"action"});
    json schema = plain("array");
    schema["minItems"] = 1;
    schema["items"] = std::move(item);
    return schema;
}

} // namespace acecode::documents

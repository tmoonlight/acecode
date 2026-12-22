#include "sheet_comments.hpp"

#include "ooxml/edit_params.hpp"
#include "ooxml/package_parts.hpp"
#include "ooxml/xml_elements.hpp"
#include "utils/uuid.hpp"

#include <algorithm>
#include <cstdlib>
#include <set>

namespace acecode::documents {
namespace {

using ooxml::edit::fail;

constexpr const char* kThreads = "http://schemas.microsoft.com/office/spreadsheetml/2018/threadedcomments";
constexpr const char* kRevision = "http://schemas.microsoft.com/office/spreadsheetml/2014/revision";
constexpr const char* kBackupHead =
    "[Threaded comment]\n\nYour version of Excel allows you to read this threaded comment; however, any edits to it will get removed if the file "
    "is opened in a newer version of Excel. Learn more: https://go.microsoft.com/fwlink/?linkid=870924\n\n";

struct Threaded {
    int node = -1;
    std::string id;
    std::string parent;
    CellAt at;
    bool done = false;
    CommentMessage content;
};

std::string new_guid() {
    auto id = generate_uuid();
    std::transform(id.begin(), id.end(), id.begin(), [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; });
    return "{" + id + "}";
}

std::map<std::string, std::string> people(const Package& package, const Workbook& workbook) {
    std::map<std::string, std::string> out;
    const auto doc = parsed_part(package, related_part(package, workbook.part(), "person"));
    if (!doc) return out;
    for (const int index : doc->children(doc->root(), "person")) out[doc->node(index).value("id")] = doc->node(index).value("displayName");
    return out;
}

// 每一串的批注本身在前,回复按时间在后。
std::vector<Threaded> read_threads(const XmlDocument& doc, const std::map<std::string, std::string>& names) {
    std::vector<Threaded> out;
    for (const int index : doc.children(doc.root(), "threadedComment")) {
        const auto& node = doc.node(index);
        const auto at = parse_cell(node.value("ref"));
        if (!at) continue;
        Threaded item;
        item.node = index;
        item.id = node.value("id");
        item.parent = node.value("parentId");
        item.at = *at;
        const auto done = node.value("done");
        item.done = done == "1" || done == "true";
        const auto person = names.find(node.value("personId"));
        if (person != names.end()) item.content.author = person->second;
        item.content.date = node.value("dT").substr(0, 19) + "Z";
        const int text = doc.child(index, "text");
        if (text >= 0) item.content.text = doc.text_of(text);
        out.push_back(std::move(item));
    }
    std::stable_sort(out.begin(), out.end(), [](const Threaded& a, const Threaded& b) {
        if (a.at.row != b.at.row) return a.at.row < b.at.row;
        if (a.at.column != b.at.column) return a.at.column < b.at.column;
        if (a.parent.empty() != b.parent.empty()) return a.parent.empty();
        return a.content.date < b.content.date;
    });
    return out;
}

struct Note {
    int node = -1;
    CellAt at;
    CommentMessage content;
};
std::vector<Note> read_notes(const XmlDocument& doc) {
    std::vector<std::string> authors;
    for (const int index : doc.children(doc.child(0, "authors"), "author")) authors.push_back(doc.text_of(index));
    std::vector<Note> out;
    for (const int index : doc.children(doc.child(0, "commentList"), "comment")) {
        const auto at = parse_cell(doc.node(index).value("ref"));
        if (!at) continue;
        Note note;
        note.node = index;
        note.at = *at;
        const auto author = static_cast<std::size_t>(std::atoi(doc.node(index).value("authorId").c_str()));
        if (author < authors.size()) note.content.author = authors[author];
        if (const int text = doc.child(index, "text"); text >= 0) note.content.text = rich_text(doc.inner(text));
        out.push_back(std::move(note));
    }
    return out;
}

// 绘图部件里不一定是合格的 XML(旧版 Excel 会写没有结束标签的 <br>),所以按文字找:这一格的备注框从哪到哪。
std::pair<std::size_t, std::size_t> note_shape(const std::string& vml, CellAt at) {
    const auto number = [](const std::string& block, const char* element) {
        const auto open = block.find(element);
        return open == std::string::npos ? -1 : std::atoi(block.c_str() + open + std::char_traits<char>::length(element));
    };
    for (auto found = vml.find(":shape"); found != std::string::npos; found = vml.find(":shape", found + 1)) {
        const char next = found + 6 < vml.size() ? vml[found + 6] : '\0';
        const auto open = vml.rfind('<', found);
        if (open == std::string::npos || vml[open + 1] == '/' || !(next == ' ' || next == '\r' || next == '\n' || next == '\t' || next == '>')) continue;
        const auto close = "</" + vml.substr(open + 1, found - open - 1) + ":shape>";
        const auto stop = vml.find(close, found);
        if (stop == std::string::npos) continue;
        const auto block = vml.substr(open, stop + close.size() - open);
        if (block.find("\"Note\"") != std::string::npos && number(block, ":Row>") == at.row - 1 && number(block, ":Column>") == at.column - 1) {
            return {open, stop + close.size()};
        }
    }
    return {std::string::npos, std::string::npos};
}

std::string text_element(const std::string& prefix, const std::string& name, const std::string& text) {
    return "<" + prefix + name + " xml:space=\"preserve\">" + xml_escape_text(encode_cell_text(text)) + "</" + prefix + name + ">";
}

const char* const kUnreadable = "the comments of this sheet cannot be read";

} // namespace

std::vector<DocumentComment> sheet_comments(const Package& package, const Workbook& workbook, int wanted) {
    std::vector<DocumentComment> out;
    const auto names = people(package, workbook);
    for (std::size_t i = 0; i < workbook.sheets().size(); ++i) {
        const auto& sheet = workbook.sheets()[i];
        if (!sheet.worksheet || (wanted >= 0 && static_cast<int>(i) != wanted)) continue;
        std::vector<std::pair<CellAt, DocumentComment>> found;
        if (const auto doc = parsed_part(package, related_part(package, sheet.part, "threadedComment"))) {
            for (auto& item : read_threads(*doc, names)) {
                if (found.empty() || !(found.back().first == item.at)) { // Excel 一格只有一串
                    found.emplace_back(item.at, DocumentComment{});
                    found.back().second.resolved = item.done;
                }
                found.back().second.messages.push_back(std::move(item.content));
            }
        }
        const auto threads = found.size();
        if (const auto doc = parsed_part(package, related_part(package, sheet.part, "comments"))) {
            for (auto& note : read_notes(*doc)) {
                const auto same = [&note](const auto& item) { return item.first == note.at; };
                if (std::any_of(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(threads), same)) continue; // 新式批注的备份
                found.emplace_back(note.at, DocumentComment{});
                found.back().second.note = true;
                found.back().second.messages.push_back(std::move(note.content));
            }
        }
        std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
            return a.first.row != b.first.row ? a.first.row < b.first.row : a.first.column < b.first.column;
        });
        for (auto& [at, comment] : found) {
            comment.id = comment.place = sheet.name + "!" + cell_name(at);
            out.push_back(std::move(comment));
        }
    }
    return out;
}

std::string describe_sheet_comments(const Package& package, const Workbook& workbook, int index, const std::optional<CellRange>& range,
                                    std::size_t max_bytes) {
    auto comments = sheet_comments(package, workbook, index);
    if (range) {
        comments.erase(std::remove_if(comments.begin(), comments.end(), [&range](const DocumentComment& comment) {
            const auto at = parse_cell(comment.place.substr(comment.place.rfind('!') + 1));
            return at && !range->contains(*at);
        }), comments.end());
    }
    auto out = describe_comments(comments, max_bytes);
    std::string others;
    for (int i = 0; i < static_cast<int>(workbook.sheets().size()); ++i) {
        const auto count = i == index ? 0 : sheet_comments(package, workbook, i).size();
        if (count) others += (others.empty() ? "" : ", ") + workbook.sheets()[static_cast<std::size_t>(i)].name + " (" + std::to_string(count) + ")";
    }
    return others.empty() ? out : out + "\nOther sheets with comments: " + others + "\n";
}

SheetNotes sheet_notes(const Package& package, const Workbook& workbook, int index) {
    SheetNotes out;
    const auto& part = workbook.sheets()[static_cast<std::size_t>(index)].part;
    if (const auto doc = parsed_part(package, related_part(package, part, "threadedComment"))) {
        for (const auto& item : read_threads(*doc, {})) out[item.at].threads += node_xml(*doc, item.node);
    }
    const auto doc = parsed_part(package, related_part(package, part, "comments"));
    if (!doc) return out;
    std::string vml; // 页眉页脚的图片也是这种部件,不止一个时都看
    for (const auto& link : package.relationships(part)) {
        constexpr std::string_view kKind = "/vmlDrawing";
        if (link.type.size() > kKind.size() && link.type.compare(link.type.size() - kKind.size(), kKind.size(), kKind) == 0) vml += package.read(link.target).value_or("");
    }
    for (auto& note : read_notes(*doc)) {
        auto& item = out[note.at];
        item.backup = node_xml(*doc, note.node);
        item.author = static_cast<std::size_t>(std::atoi(doc->node(note.node).value("authorId").c_str()));
        item.author_name = std::move(note.content.author);
        const auto [begin, end] = note_shape(vml, note.at);
        if (begin != std::string::npos) item.shape = vml.substr(begin, end - begin);
    }
    return out;
}

void SheetCommentEditor::restore(int index, const SheetNotes& before, const SheetNotes& after) {
    std::set<CellAt> cells;
    for (const auto* side : {&before, &after}) for (const auto& [at, notes] : *side) cells.insert(at);
    const auto on = [](const SheetNotes& side, CellAt at) {
        const auto found = side.find(at);
        return found == side.end() ? CellNotes{} : found->second;
    };
    const auto now = sheet_notes(package_, workbook_, index);
    const auto required_part = [this, index](const char* kind) {
        auto name = related_part(package_, info(index).part, kind);
        if (name.empty()) fail(kChangedAgain);
        return name;
    };
    for (const auto at : cells) {
        const auto wanted = on(before, at);
        const auto expected = on(after, at);
        if (wanted.same(expected)) continue;
        const auto current = on(now, at);
        if (!current.same(expected)) fail(kChangedAgain);
        if (!current.empty()) remove(index, at);
        if (!wanted.threads.empty()) {
            const auto name = required_part("threadedComment");
            auto xml = package_.read(name).value_or("");
            append_element(xml, wanted.threads);
            package_.write(name, std::move(xml));
        }
        if (!wanted.backup.empty()) {
            const auto name = required_part("comments");
            const auto doc = parsed_part(package_, name);
            const auto authors = doc ? doc->children(doc->child(0, "authors"), "author") : std::vector<int>{};
            const int list = doc ? doc->child(0, "commentList") : -1;
            if (list < 0 || wanted.author >= authors.size() || doc->text_of(authors[wanted.author]) != wanted.author_name) fail(kChangedAgain);
            const auto& node = doc->node(list);
            auto next = apply_xml_edits(doc->text(), {{node.begin, node.end, with_child(node_xml(*doc, list), {}, {}, "", wanted.backup)}});
            if (!next) fail(kUnreadable);
            package_.write(name, std::move(*next));
        }
        if (!wanted.shape.empty()) {
            const auto name = known_drawing(index);
            auto vml = name.empty() ? std::string{} : package_.read(name).value_or("");
            const auto close = vml.rfind("</");
            if (close == std::string::npos) fail(kChangedAgain);
            package_.write(name, vml.insert(close, wanted.shape));
        }
    }
}

SheetCommentEditor::Found SheetCommentEditor::kind_at(int index, CellAt at) const {
    if (const auto doc = parsed_part(package_, related_part(package_, info(index).part, "threadedComment"))) {
        for (const auto& item : read_threads(*doc, {})) if (item.at == at) return Found::Thread;
    }
    if (const auto doc = parsed_part(package_, related_part(package_, info(index).part, "comments"))) {
        for (const auto& note : read_notes(*doc)) if (note.at == at) return Found::Note;
    }
    return Found::None;
}

CellAt SheetCommentEditor::anchor(int index, CellAt at) const {
    std::string error;
    const auto* sheet = workbook_.sheet(index, &error);
    if (!sheet) fail(error);
    const auto& doc = sheet->frame();
    if (const int protection = doc.child(0, "sheetProtection"); protection >= 0) {
        const auto on = [&doc, protection](const char* name) {
            const auto value = doc.node(protection).value(name);
            return value == "1" || value == "true";
        };
        if (on("sheet") && on("objects")) fail("the sheet \"" + info(index).name + "\" is protected; unprotect it in Excel first");
    }
    for (const auto& area : sheet->merged()) if (area.contains(at)) return area.first;
    return at;
}

void SheetCommentEditor::require_thread(int index, CellAt at) const {
    switch (kind_at(index, at)) {
    case Found::Thread: return;
    case Found::Note: fail(name(index, at) + " has an old-style note, which cannot be answered or resolved; it can be changed or deleted");
    case Found::None: fail("there is no comment on " + name(index, at));
    }
}

std::string SheetCommentEditor::person() {
    const auto part = ensure_related_part(package_, workbook_.part(),
        {"http://schemas.microsoft.com/office/2017/10/relationships/person", "application/vnd.ms-excel.person+xml", "xl/persons/person.xml",
         std::string("<personList xmlns=\"") + kThreads + "\"></personList>"});
    for (const auto& [id, name] : people(package_, workbook_)) if (name == author_) return id;
    auto xml = package_.read(part).value_or("");
    const auto doc = XmlDocument::parse(xml);
    if (!doc) fail(kUnreadable);
    const auto id = new_guid();
    const auto name = xml_escape_attribute(author_);
    append_element(xml, "<" + name_prefix(doc->node(0)) + "person displayName=\"" + name + "\" id=\"" + id + "\" userId=\"" + name + "\" providerId=\"None\"/>");
    package_.write(part, std::move(xml));
    return id;
}

void SheetCommentEditor::add(int index, CellAt given, const std::string& text) {
    const auto at = anchor(index, given);
    if (visible_characters(text).empty()) fail("the comment text must not be empty");
    switch (kind_at(index, at)) {
    case Found::Thread: fail(name(index, at) + " already has a comment; reply to it instead");
    case Found::Note: fail(name(index, at) + " already has an old-style note; change or delete that note instead");
    case Found::None: break;
    }
    const auto who = person();
    const auto part = ensure_related_part(package_, info(index).part,
        {"http://schemas.microsoft.com/office/2017/10/relationships/threadedComment", "application/vnd.ms-excel.threadedcomments+xml",
         "xl/threadedComments/threadedComment1.xml", std::string("<ThreadedComments xmlns=\"") + kThreads + "\"></ThreadedComments>"});
    auto xml = package_.read(part).value_or("");
    const auto doc = XmlDocument::parse(xml);
    if (!doc) fail(kUnreadable);
    const auto prefix = name_prefix(doc->node(0));
    append_element(xml, "<" + prefix + "threadedComment ref=\"" + cell_name(at) + "\" dT=\"" + utc_timestamp() + "\" personId=\"" + who + "\" id=\"" + new_guid() +
                            "\"><" + prefix + "text>" + xml_escape_text(text) + "</" + prefix + "text></" + prefix + "threadedComment>");
    package_.write(part, std::move(xml));
    write_backup(index, at);
}

void SheetCommentEditor::reply(int index, CellAt given, const std::string& text) {
    const auto at = anchor(index, given);
    require_thread(index, at);
    if (visible_characters(text).empty()) fail("the comment text must not be empty");
    const auto who = person();
    const auto part = related_part(package_, info(index).part, "threadedComment");
    auto xml = package_.read(part).value_or("");
    const auto doc = XmlDocument::parse(xml);
    if (!doc) fail(kUnreadable);
    std::string root;
    std::size_t place = 0;
    for (const auto& item : read_threads(*doc, {})) {
        if (!(item.at == at)) continue;
        if (root.empty()) root = item.id;
        place = std::max(place, doc->node(item.node).end);
    }
    const auto prefix = name_prefix(doc->node(0));
    const auto element = "<" + prefix + "threadedComment ref=\"" + cell_name(at) + "\" dT=\"" + utc_timestamp() + "\" personId=\"" + who + "\" id=\"" + new_guid() +
                         "\" parentId=\"" + root + "\"><" + prefix + "text>" + xml_escape_text(text) + "</" + prefix + "text></" + prefix + "threadedComment>";
    if (auto next = apply_xml_edits(xml, {{place, place, element}})) package_.write(part, std::move(*next));
    write_backup(index, at);
}

void SheetCommentEditor::resolve(int index, CellAt given, bool resolved) {
    const auto at = anchor(index, given);
    require_thread(index, at);
    const auto part = related_part(package_, info(index).part, "threadedComment");
    const auto doc = parsed_part(package_, part);
    for (const auto& item : read_threads(*doc, {})) {
        if (!(item.at == at)) continue;
        if (auto next = apply_xml_edits(doc->text(), {set_attribute_edit(doc->node(item.node), "done", resolved ? "1" : "0")})) package_.write(part, std::move(*next));
        return;
    }
}

void SheetCommentEditor::remove(int index, CellAt given) {
    const auto at = anchor(index, given);
    if (kind_at(index, at) == Found::None) fail("there is no comment on " + name(index, at));
    const auto drop = [this](const std::string& part, const XmlDocument& doc, const std::vector<int>& nodes) {
        std::vector<XmlEdit> edits;
        for (const int node : nodes) edits.push_back(remove_node_edit(doc.node(node)));
        if (auto next = apply_xml_edits(doc.text(), std::move(edits))) package_.write(part, std::move(*next));
    };
    const auto threads = related_part(package_, info(index).part, "threadedComment");
    if (const auto doc = parsed_part(package_, threads)) {
        std::vector<int> nodes;
        for (const auto& item : read_threads(*doc, {})) if (item.at == at) nodes.push_back(item.node);
        drop(threads, *doc, nodes);
    }
    const auto notes = related_part(package_, info(index).part, "comments");
    if (const auto doc = parsed_part(package_, notes)) {
        std::vector<int> nodes;
        for (const auto& note : read_notes(*doc)) if (note.at == at) nodes.push_back(note.node);
        drop(notes, *doc, nodes);
    }
    const auto shapes = known_drawing(index);
    auto vml = shapes.empty() ? std::string{} : package_.read(shapes).value_or("");
    const auto [begin, end] = note_shape(vml, at);
    if (begin != std::string::npos) package_.write(shapes, vml.erase(begin, end - begin));
}

void SheetCommentEditor::set_note(int index, CellAt given, const std::string& text) {
    const auto at = anchor(index, given);
    switch (kind_at(index, at)) {
    case Found::Note: break;
    case Found::Thread: fail(name(index, at) + " has a comment, not an old-style note; reply to it instead");
    case Found::None: fail("there is no note on " + name(index, at));
    }
    if (visible_characters(text).empty()) fail("the note text must not be empty; delete the note instead");
    const auto part = related_part(package_, info(index).part, "comments");
    const auto doc = parsed_part(package_, part);
    for (const auto& note : read_notes(*doc)) {
        if (!(note.at == at)) continue;
        const auto prefix = name_prefix(doc->node(0));
        const int body = doc->child(note.node, "text");
        const auto runs = doc->children(body, "r");
        const int style = runs.empty() ? -1 : doc->child(runs.back(), "rPr"); // 前面几截常常是加粗的作者名
        const auto content = "<" + prefix + "text><" + prefix + "r>" + (style < 0 ? std::string{} : node_xml(*doc, style)) + text_element(prefix, "t", text) + "</" + prefix + "r></" + prefix + "text>";
        const XmlEdit edit = body < 0 ? XmlEdit{doc->node(note.node).close_begin, doc->node(note.node).close_begin, content}
                                      : XmlEdit{doc->node(body).begin, doc->node(body).end, content};
        if (auto next = apply_xml_edits(doc->text(), {edit})) package_.write(part, std::move(*next));
        return;
    }
}

void SheetCommentEditor::write_backup(int index, CellAt at) {
    std::string id;
    std::string shown = kBackupHead;
    const auto threads = parsed_part(package_, related_part(package_, info(index).part, "threadedComment"));
    if (!threads) fail(kUnreadable);
    for (const auto& item : read_threads(*threads, {})) {
        if (!(item.at == at)) continue;
        shown += (id.empty() ? "Comment:\n    " : "\nReply:\n    ") + item.content.text;
        if (id.empty()) id = item.id;
    }
    const auto main = parsed_part(package_, workbook_.part());
    const bool strict = main && strict_format(*main);
    const auto part = ensure_related_part(package_, info(index).part,
        {office_relation(strict, "comments"), "application/vnd.openxmlformats-officedocument.spreadsheetml.comments+xml", "xl/comments1.xml",
         std::string("<comments xmlns=\"") + (strict ? "http://purl.oclc.org/ooxml/spreadsheetml/main" : "http://schemas.openxmlformats.org/spreadsheetml/2006/main") +
             "\"><authors></authors><commentList></commentList></comments>"});
    auto xml = package_.read(part).value_or("");
    const auto revision = root_prefix(xml, kRevision, "xr");
    const auto doc = XmlDocument::parse(xml);
    const int authors = doc ? doc->child(0, "authors") : -1;
    const int list = doc ? doc->child(0, "commentList") : -1;
    if (authors < 0 || list < 0) fail(kUnreadable);
    const auto prefix = name_prefix(doc->node(0));
    const auto body = "<" + prefix + "text>" + text_element(prefix, "t", shown) + "</" + prefix + "text>";
    const auto notes = read_notes(*doc);
    const auto known = std::find_if(notes.begin(), notes.end(), [at](const Note& note) { return note.at == at; });
    std::vector<XmlEdit> edits;
    if (known != notes.end()) {
        const int text = doc->child(known->node, "text");
        if (text >= 0) edits.push_back({doc->node(text).begin, doc->node(text).end, body});
    } else {
        const auto count = doc->children(authors, "author").size();
        const auto extended = [&doc](int node, const std::string& child) {
            const auto& item = doc->node(node);
            return XmlEdit{item.begin, item.end, with_child(node_xml(*doc, node), {}, {}, "", child)};
        };
        edits.push_back(extended(authors, "<" + prefix + "author>tc=" + id + "</" + prefix + "author>"));
        edits.push_back(extended(list, "<" + prefix + "comment ref=\"" + cell_name(at) + "\" authorId=\"" + std::to_string(count) + "\" shapeId=\"0\" " +
                                           revision + "uid=\"" + id + "\">" + body + "</" + prefix + "comment>"));
    }
    auto next = apply_xml_edits(xml, std::move(edits));
    if (!next) fail(kUnreadable);
    package_.write(part, std::move(*next));
    if (known == notes.end()) add_shape(index, at);
}

std::string SheetCommentEditor::known_drawing(int index) const {
    if (const auto made = links_.find(index); made != links_.end()) return made->second.part;
    // 页眉页脚的图片也是同一种部件,只能按工作表里 legacyDrawing 指的那个来认。
    const auto& frame = workbook_.sheet(index)->frame();
    if (const int element = frame.child(0, "legacyDrawing"); element >= 0) {
        const auto id = attribute_of(frame.node(element), "id");
        for (const auto& link : package_.relationships(info(index).part)) if (link.id == id && package_.has(link.target)) return link.target;
        fail(kUnreadable);
    }
    return {};
}

std::string SheetCommentEditor::drawing(int index) {
    if (auto known = known_drawing(index); !known.empty()) return known;
    const auto part = package_.has("xl/drawings/vmlDrawing1.vml") ? next_part_name(package_, "xl/drawings/vmlDrawing1.vml") : std::string("xl/drawings/vmlDrawing1.vml");
    package_.write(part, "<xml xmlns:v=\"urn:schemas-microsoft-com:vml\" xmlns:o=\"urn:schemas-microsoft-com:office:office\" "
                         "xmlns:x=\"urn:schemas-microsoft-com:office:excel\"><o:shapelayout v:ext=\"edit\"><o:idmap v:ext=\"edit\" data=\"" + std::to_string(index + 1) +
                         "\"/></o:shapelayout></xml>");
    add_extension_type(package_, "vml", "application/vnd.openxmlformats-officedocument.vmlDrawing");
    const auto main = parsed_part(package_, workbook_.part());
    const auto id = add_relationship(package_, info(index).part, office_relation(main && strict_format(*main), "vmlDrawing"), part);
    links_[index] = {id, part};
    return part;
}

void SheetCommentEditor::add_shape(int index, CellAt at) {
    const auto part = drawing(index);
    auto vml = package_.read(part).value_or("");
    if (note_shape(vml, at).first != std::string::npos) return;
    const auto close = vml.rfind("</");
    if (close == std::string::npos) fail(kUnreadable);
    constexpr std::string_view kShape = "_x0000_s";
    int number = (index + 1) * 1024;
    int order = 0;
    for (auto found = vml.find(kShape); found != std::string::npos; found = vml.find(kShape, found + 1)) {
        number = std::max(number, std::atoi(vml.c_str() + found + kShape.size()));
        ++order;
    }
    const std::string names = " xmlns:v=\"urn:schemas-microsoft-com:vml\" xmlns:o=\"urn:schemas-microsoft-com:office:office\" xmlns:x=\"urn:schemas-microsoft-com:office:excel\"";
    std::string shape;
    if (vml.find("\"_x0000_t202\"") == std::string::npos) {
        shape += "<v:shapetype" + names + " id=\"_x0000_t202\" coordsize=\"21600,21600\" o:spt=\"202\" path=\"m,l,21600r21600,l21600,xe\"><v:stroke joinstyle=\"miter\"/>"
                 "<v:path gradientshapeok=\"t\" o:connecttype=\"rect\"/></v:shapetype>";
    }
    const auto place = [](int value) { return std::to_string(value) + ", "; };
    const int top = std::clamp(at.row - 2, 0, kMaxRow - 5); // 备注框伸出表格末尾时 Excel 打不开整份文件
    const int left = std::min(at.column, kMaxColumn - 3);
    shape += "<v:shape" + names + " id=\"" + std::string(kShape) + std::to_string(number + 1) + "\" type=\"#_x0000_t202\" style=\"position:absolute;margin-left:100pt;"
             "margin-top:10pt;width:144pt;height:79pt;z-index:" + std::to_string(order + 1) + ";visibility:hidden\" fillcolor=\"infoBackground [80]\" strokecolor=\"none [81]\" "
             "o:insetmode=\"auto\"><v:fill color2=\"infoBackground [80]\"/><v:shadow color=\"none [81]\" obscured=\"t\"/><v:path o:connecttype=\"none\"/>"
             "<v:textbox style=\"mso-direction-alt:auto\"><div style=\"text-align:left\"></div></v:textbox><x:ClientData ObjectType=\"Note\"><x:MoveWithCells/>"
             "<x:SizeWithCells/><x:Anchor>" + place(left) + "15, " + place(top) + "2, " + place(left + 2) + "31, " + place(top + 4) + "1</x:Anchor><x:AutoFill>False</x:AutoFill>"
             "<x:Row>" + std::to_string(at.row - 1) + "</x:Row><x:Column>" + std::to_string(at.column - 1) + "</x:Column></x:ClientData></v:shape>";
    package_.write(part, vml.insert(close, shape));
}

void SheetCommentEditor::finish() {
    static const std::set<std::string_view> kAfter{"legacyDrawingHF", "drawingHF", "picture", "oleObjects", "controls", "webPublishItems", "tableParts", "extLst"};
    for (const auto& [index, link] : links_) {
        const auto& source = *workbook_.sheet(index);
        const auto& frame = source.frame();
        auto place = frame.node(0).close_begin;
        for (const int child : frame.node(0).children) {
            auto local = frame.node(child).local;
            if (local == "AlternateContent") { // 控件常常包在兼容写法里
                for (const auto* name : {"controls", "oleObjects"}) if (frame.descendant(child, name) >= 0) local = name;
            }
            if (!kAfter.count(local)) continue;
            place = frame.node(child).begin;
            break;
        }
        // 格子可能已经改过,但它们都在前面:从末尾倒数的位置不变。
        const auto tail = source.text().size() - source.from_frame(place);
        auto xml = package_.read(info(index).part).value_or("");
        const auto known = frame.prefix_for(0, "http://schemas.openxmlformats.org/officeDocument/2006/relationships");
        const auto strict = frame.prefix_for(0, "http://purl.oclc.org/ooxml/officeDocument/relationships");
        const auto prefix = known && !known->empty() ? *known : strict && !strict->empty() ? *strict : std::string{};
        const auto id = prefix.empty() ? "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" r:id=\"" + link.id + "\"" : prefix + ":id=\"" + link.id + "\"";
        xml.insert(xml.size() - tail, "<" + source.prefix() + "legacyDrawing " + id + "/>");
        package_.write(info(index).part, std::move(xml));
    }
}

} // namespace acecode::documents

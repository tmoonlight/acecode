#include "word_comments.hpp"

#include "ooxml/edit_params.hpp"
#include "ooxml/xml_elements.hpp"
#include "utils/uuid.hpp"
#include "word_text.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <map>

namespace acecode::documents {
namespace {

using ooxml::edit::fail;

constexpr std::size_t kQuoteCharacters = 80;
constexpr const char* kWord14 = "http://schemas.microsoft.com/office/word/2010/wordml";
constexpr const char* kWord15 = "http://schemas.microsoft.com/office/word/2012/wordml";

bool is_on(const std::string& value) { return value == "1" || value == "true" || value == "on"; }

struct Message {
    std::string id;
    std::string para;
    CommentMessage content;
};

std::vector<Message> read_messages(const XmlDocument& doc) {
    std::vector<Message> out;
    for (const int index : doc.children(doc.root(), "comment")) {
        const auto& node = doc.node(index);
        Message message;
        message.id = attribute_of(node, "id");
        message.content.author = attribute_of(node, "author");
        // Word 写的是当地时间,却也带着表示世界时间的 Z;它自己显示时不看这个 Z。
        message.content.date = attribute_of(node, "date");
        if (!message.content.date.empty() && message.content.date.back() == 'Z') message.content.date.pop_back();
        bool first = true;
        for (const int paragraph : doc.descendants(index, "p")) {
            if (!first) message.content.text += '\n';
            first = false;
            for (const char c : read_line(doc, paragraph, {}).text) message.content.text += c == '\v' ? '\n' : c;
            message.para = attribute_of(doc.node(paragraph), "paraId");
        }
        out.push_back(std::move(message));
    }
    return out;
}

struct Extended {
    std::string parent;
    bool done = false;
};
std::map<std::string, Extended> read_extended(const Package& package, const std::string& part) {
    std::map<std::string, Extended> out;
    const auto doc = parsed_part(package, part);
    if (!doc) return out;
    for (const int index : doc->children(doc->root(), "commentEx")) {
        const auto& node = doc->node(index);
        out[attribute_of(node, "paraId")] = {attribute_of(node, "paraIdParent"), is_on(attribute_of(node, "done"))};
    }
    return out;
}

std::set<std::string> referenced(const XmlDocument& doc) {
    std::set<std::string> out;
    for (const int index : doc.descendants(doc.root(), "commentReference")) out.insert(attribute_of(doc.node(index), "id"));
    return out;
}

// 批注标记在正文里的位置:第几段,前面有几个看得见的字。图片、公式、脚注这些不算字。
struct Spot {
    std::size_t paragraph = 0;
    std::size_t at = 0;
};
class Places {
public:
    explicit Places(const WordDocument& document) : document_(document) {}

    Spot spot(int marker, bool opening) {
        const auto& all = document_.paragraphs;
        const auto after = std::upper_bound(all.begin(), all.end(), marker, [](int node, const WordParagraph& item) { return node < item.node; });
        const auto before = static_cast<std::size_t>(after - all.begin());
        const auto& doc = *document_.doc;
        if (before && doc.node(all[before - 1].node).end > doc.node(marker).begin) {
            std::size_t at = 0;
            for (const auto& piece : line(before)) if (piece.node < marker) at += visible_length(piece.text);
            return {before, at};
        }
        // 夹在两段之间:起点算后一段的开头,终点算前一段的末尾。
        if (opening && before < all.size()) return {before + 1, 0};
        return {before, before ? length(before) : 0};
    }

    std::string quote(const Spot& from, const Spot& to) {
        std::string out;
        std::size_t shown = 0;
        for (auto number = from.paragraph; number && number <= to.paragraph; ++number) {
            std::string text;
            for (const auto& piece : line(number)) text += piece.text;
            const auto characters = visible_characters(text);
            const auto start = number == from.paragraph ? from.at : 0;
            const auto stop = number == to.paragraph ? to.at : std::string::npos;
            std::size_t at = 0;
            std::size_t begin = std::string::npos;
            std::size_t end = 0;
            for (const auto& item : characters) {
                if (at >= start && at < stop) {
                    if (shown++ == kQuoteCharacters) return out + (begin == std::string::npos ? "" : text.substr(begin, end - begin)) + "…";
                    if (begin == std::string::npos) begin = item.begin;
                    end = item.end;
                }
                at += item.units();
            }
            if (begin != std::string::npos) out += (out.empty() ? "" : " ") + text.substr(begin, end - begin);
        }
        return out;
    }

private:
    struct Piece {
        int node = -1;
        std::string text;
    };
    const std::vector<Piece>& line(std::size_t number) {
        const auto known = lines_.find(number);
        if (known != lines_.end()) return known->second;
        auto& out = lines_[number];
        const auto& paragraph = document_.paragraphs[number - 1];
        for (auto& atom : read_line(*document_.doc, paragraph.node, paragraph.fields).atoms) {
            if (atom.kind != WordAtom::Kind::Object) out.push_back({atom.node, std::move(atom.text)});
        }
        return out;
    }
    std::size_t length(std::size_t number) {
        std::size_t out = 0;
        for (const auto& piece : line(number)) out += visible_length(piece.text);
        return out;
    }

    const WordDocument& document_;
    std::map<std::size_t, std::vector<Piece>> lines_;
};

struct Markers {
    int start = -1;
    int end = -1;
    int reference = -1;
};
std::map<std::string, Markers> markers_of(const XmlDocument& doc) {
    std::map<std::string, Markers> out;
    for (std::size_t i = 0; i < doc.nodes().size(); ++i) {
        const auto& node = doc.nodes()[i];
        const int index = static_cast<int>(i);
        if (node.local == "commentRangeStart") out[attribute_of(node, "id")].start = index;
        else if (node.local == "commentRangeEnd") out[attribute_of(node, "id")].end = index;
        else if (node.local == "commentReference") out[attribute_of(node, "id")].reference = index;
    }
    return out;
}

// 引用所在的 run。只装着引用时整个算它的。
int reference_run(const XmlDocument& doc, int reference) {
    const int run = doc.node(reference).parent;
    if (doc.node(run).local != "r") return reference;
    for (const int child : doc.node(run).children) if (child != reference && doc.node(child).local != "rPr") return reference;
    return run;
}

std::string style_named(const Package& package, const WordDocument& document, const std::string& type, const std::string& name) {
    const auto doc = parsed_part(package, related_part(package, document.part, "styles"));
    if (!doc) return {};
    for (const int index : doc->children(doc->root(), "style")) {
        const int label = doc->child(index, "name");
        if (attribute_of(doc->node(index), "type") == type && label >= 0 && attribute_of(doc->node(label), "val") == name) {
            return attribute_of(doc->node(index), "styleId");
        }
    }
    return {};
}

// 去掉根元素下 attribute 的值在 values 里的那些元素。
void drop_elements(Package& package, const std::string& part, std::string_view attribute, const std::set<std::string>& values) {
    const auto doc = parsed_part(package, part);
    if (!doc || values.empty()) return;
    std::vector<XmlEdit> edits;
    for (const int index : doc->node(0).children) if (values.count(attribute_of(doc->node(index), attribute))) edits.push_back(remove_node_edit(doc->node(index)));
    if (edits.empty()) return;
    if (auto next = apply_xml_edits(doc->text(), std::move(edits))) package.write(part, std::move(*next));
}

const char* const kCannotEdit = "the comments in this document cannot be read";

} // namespace

std::vector<DocumentComment> word_comments(const Package& package, const WordDocument& document) {
    std::vector<DocumentComment> out;
    const auto doc = parsed_part(package, related_part(package, document.part, "comments"));
    if (!doc) return out;
    auto messages = read_messages(*doc);
    const auto extended = read_extended(package, related_part(package, document.part, "commentsExtended"));
    const auto markers = markers_of(*document.doc);
    // Word 按引用在正文里的先后排回复,不看它们在批注部件里的次序。
    const auto rank_of = [&markers](const Message& message) {
        const auto found = markers.find(message.id);
        return found == markers.end() || found->second.reference < 0 ? std::numeric_limits<int>::max() : found->second.reference;
    };
    std::stable_sort(messages.begin(), messages.end(), [&rank_of](const Message& a, const Message& b) { return rank_of(a) < rank_of(b); });
    auto elsewhere = std::set<std::string>{}; // 脚注、尾注里的批注:列出来,但说不出在第几段
    for (const auto* kind : {"footnotes", "endnotes"}) {
        if (const auto notes = parsed_part(package, related_part(package, document.part, kind))) elsewhere.merge(referenced(*notes));
    }
    std::map<std::string, std::string> parent_of; // 段落编号 → 所属批注的段落编号
    for (const auto& [para, info] : extended) if (!info.parent.empty()) parent_of[para] = info.parent;
    const auto root_of = [&parent_of](std::string para) {
        for (std::size_t step = 0; step <= parent_of.size(); ++step) {
            const auto found = parent_of.find(para);
            if (found == parent_of.end()) break;
            para = found->second;
        }
        return para;
    };
    std::map<std::string, std::size_t> thread_of; // 批注的段落编号 → out 里的位置
    Places places(document);
    for (const auto& message : messages) {
        const bool is_reply = !message.para.empty() && parent_of.count(message.para);
        const auto found = markers.find(message.id);
        const bool shown = found != markers.end() && found->second.reference >= 0;
        if (is_reply) continue;
        if (!shown && !elsewhere.count(message.id)) continue; // 正文里没有引用,Word 也不显示
        DocumentComment comment;
        comment.id = message.id;
        comment.messages.push_back(message.content);
        const auto state = extended.find(message.para);
        comment.resolved = state != extended.end() && state->second.done;
        if (shown && !document.paragraphs.empty()) {
            const auto& marks = found->second;
            const auto from = places.spot(marks.start >= 0 ? marks.start : marks.reference, true);
            const auto to = places.spot(marks.end >= 0 ? marks.end : marks.reference, false);
            comment.first = from.paragraph;
            comment.last = std::max(from.paragraph, to.paragraph);
            comment.start = from.at;
            comment.end = to.paragraph == from.paragraph ? std::max(from.at, to.at) : to.at;
            comment.quote = places.quote(from, to);
            comment.place = comment.first == comment.last ? "paragraph " + std::to_string(comment.first)
                : "paragraphs " + std::to_string(comment.first) + "-" + std::to_string(comment.last);
        }
        if (!message.para.empty()) thread_of[message.para] = out.size();
        out.push_back(std::move(comment));
    }
    for (const auto& message : messages) {
        if (message.para.empty() || !parent_of.count(message.para)) continue;
        const auto found = thread_of.find(root_of(message.para));
        if (found != thread_of.end()) out[found->second].messages.push_back(message.content);
    }
    std::stable_sort(out.begin(), out.end(), [](const DocumentComment& a, const DocumentComment& b) {
        const auto rank = [](const DocumentComment& item) { return std::pair{item.first ? item.first : std::string::npos, item.start}; };
        return rank(a) < rank(b);
    });
    return out;
}

WordCommentEditor::WordCommentEditor(Package& package, const WordDocument& document, std::string author)
    : package_(package), document_(document), author_(std::move(author)) {
    comments_part_ = related_part(package_, document_.part, "comments");
    extended_part_ = related_part(package_, document_.part, "commentsExtended");
    reference_style_ = style_named(package_, document_, "character", "annotation reference");
    text_style_ = style_named(package_, document_, "paragraph", "annotation text");
}

std::vector<WordCommentEditor::Entry> WordCommentEditor::entries() const {
    std::vector<Entry> out;
    const auto doc = parsed_part(package_, comments_part_);
    if (!doc) return out;
    const auto extended = read_extended(package_, extended_part_);
    for (auto& message : read_messages(*doc)) {
        const auto found = message.para.empty() ? extended.end() : extended.find(message.para);
        out.push_back({message.id, message.para, found == extended.end() ? std::string{} : found->second.parent});
    }
    return out;
}

std::vector<WordCommentEditor::Entry> WordCommentEditor::thread(const std::string& id) const {
    const auto all = entries();
    const auto root = std::find_if(all.begin(), all.end(), [&id](const Entry& entry) { return entry.id == id; });
    if (root == all.end()) {
        std::string known;
        for (const auto& entry : all) if (entry.parent.empty()) known += (known.empty() ? "" : ", ") + entry.id;
        fail("there is no comment " + id + (known.empty() ? "; the document has no comments" : "; the document has " + known));
    }
    std::vector<Entry> out{*root};
    if (root->para.empty()) return out;
    std::set<std::string> members{root->para};
    for (bool grew = true; grew;) { // 回复也可能挂在另一条回复下面
        grew = false;
        for (const auto& entry : all) if (!entry.parent.empty() && members.count(entry.parent) && members.insert(entry.para).second) grew = true;
    }
    for (const auto& entry : all) if (entry.id != id && !entry.para.empty() && members.count(entry.para)) out.push_back(entry);
    return out;
}

std::string WordCommentEditor::fresh_para() const {
    const auto comments = package_.read(comments_part_).value_or("");
    while (true) {
        auto id = generate_uuid().substr(0, 8);
        for (auto& c : id) c = c >= 'a' ? static_cast<char>(c - 'a' + 'A') : c;
        if (id[0] > '7') id[0] = '1'; // 规定要小于 80000000
        const auto quoted = "\"" + id + "\"";
        if (id != "00000000" && comments.find(quoted) == std::string::npos && document_.doc->text().find(quoted) == std::string::npos) return id;
    }
}

void WordCommentEditor::set_extended(const std::string& para, const std::string& name, const std::string& value) {
    if (extended_part_.empty()) {
        extended_part_ = ensure_related_part(package_, document_.part,
            {"http://schemas.microsoft.com/office/2011/relationships/commentsExtended",
             "application/vnd.openxmlformats-officedocument.wordprocessingml.commentsExtended+xml", "word/commentsExtended.xml",
             std::string("<w15:commentsEx xmlns:w15=\"") + kWord15 + "\"></w15:commentsEx>"});
    }
    auto xml = package_.read(extended_part_).value_or("");
    const auto prefix = root_prefix(xml, kWord15, "w15");
    const auto doc = XmlDocument::parse(xml);
    if (!doc) fail(kCannotEdit);
    for (const int index : doc->children(doc->root(), "commentEx")) {
        if (attribute_of(doc->node(index), "paraId") != para) continue;
        if (auto next = apply_xml_edits(xml, {set_attribute_edit(doc->node(index), prefix + name, value)})) package_.write(extended_part_, std::move(*next));
        return;
    }
    const auto field = [&prefix](const std::string& key, const std::string& text) { return " " + prefix + key + "=\"" + text + "\""; };
    append_element(xml, "<" + prefix + "commentEx" + field("paraId", para) + (name == "done" ? "" : field(name, value)) +
                            field("done", name == "done" ? value : "0") + "/>");
    package_.write(extended_part_, std::move(xml));
}

// 别的部件靠段落编号认批注;较早的 Word 写的批注没有编号,用到时补一个。
void WordCommentEditor::ensure_para(const std::string& id) {
    auto xml = package_.read(comments_part_).value_or("");
    const auto prefix = root_prefix(xml, kWord14, "w14");
    const auto doc = XmlDocument::parse(xml);
    if (!doc) fail(kCannotEdit);
    for (const int index : doc->children(doc->root(), "comment")) {
        if (attribute_of(doc->node(index), "id") != id) continue;
        const auto paragraphs = doc->descendants(index, "p");
        if (paragraphs.empty()) fail("comment " + id + " is empty");
        if (auto next = apply_xml_edits(xml, {set_attribute_edit(doc->node(paragraphs.back()), prefix + "paraId", fresh_para())})) {
            package_.write(comments_part_, std::move(*next));
        }
    }
}

std::string WordCommentEditor::reference(const std::string& id) const {
    const auto& w = document_.prefix;
    return "<" + w + "r>" + (reference_style_.empty() ? "" : "<" + w + "rPr><" + w + "rStyle " + w + "val=\"" + xml_escape_attribute(reference_style_) + "\"/></" + w + "rPr>") +
           "<" + w + "commentReference " + w + "id=\"" + id + "\"/></" + w + "r>";
}

// 写一条批注或回复,返回编号。
std::string WordCommentEditor::append(const std::string& text, const std::string& parent) {
    if (visible_characters(text).empty()) fail("the comment text must not be empty");
    if (comments_part_.empty()) {
        // 正文用的是严格格式时,这里也要用同一个命名空间。
        const auto prefix = document_.prefix.empty() ? std::string{} : document_.prefix.substr(0, document_.prefix.size() - 1);
        auto name = document_.doc->node(0).value(prefix.empty() ? "xmlns" : "xmlns:" + prefix);
        if (name.empty()) name = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
        comments_part_ = ensure_related_part(package_, document_.part,
            {office_relation(strict_format(*document_.doc), "comments"),
             "application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml", "word/comments.xml",
             "<w:comments xmlns:w=\"" + name + "\"></w:comments>"});
    }
    auto xml = package_.read(comments_part_).value_or("");
    const auto w14 = root_prefix(xml, kWord14, "w14");
    const auto doc = XmlDocument::parse(xml);
    if (!doc) fail(kCannotEdit);
    long number = -1;
    const auto count = [&number](const std::string& id) { number = std::max(number, std::strtol(id.c_str(), nullptr, 10)); };
    for (const int index : doc->children(doc->root(), "comment")) count(attribute_of(doc->node(index), "id"));
    for (const auto& known : referenced(*document_.doc)) count(known);
    const auto id = std::to_string(number + 1);
    const auto w = name_prefix(doc->node(0));
    const auto author = xml_escape_attribute(author_);
    const auto para = fresh_para();
    const auto style = [&w](const char* holder, const char* element, const std::string& name) {
        return name.empty() ? std::string{} : "<" + w + holder + "><" + w + element + " " + w + "val=\"" + xml_escape_attribute(name) + "\"/></" + w + holder + ">";
    };
    auto item = "<" + w + "comment " + w + "id=\"" + id + "\" " + w + "author=\"" + author + "\" " + w + "date=\"" + local_timestamp() + "\" " + w +
                "initials=\"" + xml_escape_attribute(initial_of(author_)) + "\">";
    for (std::size_t at = 0; at <= text.size();) {
        const auto stop = std::min(text.find('\n', at), text.size());
        const bool last = stop == text.size();
        item += "<" + w + "p" + (last ? " " + w14 + "paraId=\"" + para + "\"" : "") + ">" + style("pPr", "pStyle", text_style_);
        if (at == 0) item += "<" + w + "r>" + style("rPr", "rStyle", reference_style_) + "<" + w + "annotationRef/></" + w + "r>";
        if (stop > at) item += "<" + w + "r>" + run_content(w, text.substr(at, stop - at)) + "</" + w + "r>";
        item += "</" + w + "p>";
        at = stop + 1;
    }
    append_element(xml, item + "</" + w + "comment>");
    package_.write(comments_part_, std::move(xml));
    if (parent.empty()) set_extended(para, "done", "0");
    else set_extended(para, "paraIdParent", parent);

    const auto people = ensure_related_part(package_, document_.part,
        {"http://schemas.microsoft.com/office/2011/relationships/people", "application/vnd.openxmlformats-officedocument.wordprocessingml.people+xml",
         "word/people.xml", std::string("<w15:people xmlns:w15=\"") + kWord15 + "\"></w15:people>"});
    auto persons = package_.read(people).value_or("");
    const auto w15 = root_prefix(persons, kWord15, "w15");
    const auto list = XmlDocument::parse(persons);
    const bool known = list && std::any_of(list->node(0).children.begin(), list->node(0).children.end(),
        [this, &list](int index) { return attribute_of(list->node(index), "author") == author_; });
    if (list && !known) {
        append_element(persons, "<" + w15 + "person " + w15 + "author=\"" + author + "\"><" + w15 + "presenceInfo " + w15 + "providerId=\"None\" " + w15 +
                                    "userId=\"" + author + "\"/></" + w15 + "person>");
        package_.write(people, std::move(persons));
    }
    return id;
}

WordCommentEditor::Added WordCommentEditor::add(const std::string& text) {
    const auto id = append(text, {});
    const auto& w = document_.prefix;
    const auto mark = [&w, &id](const char* name) { return "<" + w + name + " " + w + "id=\"" + id + "\"/>"; };
    return {id, mark("commentRangeStart"), mark("commentRangeEnd") + reference(id)};
}

void WordCommentEditor::reply(const std::string& id, const std::string& text) {
    if (thread(id).front().para.empty()) ensure_para(id);
    const auto root = thread(id).front();
    if (!root.parent.empty()) fail("comment " + id + " is itself a reply");
    replies_.emplace_back(id, append(text, root.para));
}

void WordCommentEditor::resolve(const std::string& id, bool resolved) {
    if (thread(id).front().para.empty()) ensure_para(id);
    for (const auto& entry : thread(id)) if (!entry.para.empty()) set_extended(entry.para, "done", resolved ? "1" : "0");
}

void WordCommentEditor::remove(const std::string& id) {
    std::set<std::string> ids;
    for (const auto& entry : thread(id)) ids.insert(entry.id);
    erase(ids);
    removed_.insert(ids.begin(), ids.end());
    replies_.erase(std::remove_if(replies_.begin(), replies_.end(), [&id](const auto& item) { return item.first == id; }), replies_.end());
}

void WordCommentEditor::erase(const std::set<std::string>& ids) {
    std::set<std::string> paras;
    for (const auto& entry : entries()) if (ids.count(entry.id) && !entry.para.empty()) paras.insert(entry.para);
    drop_elements(package_, comments_part_, "id", ids);
    drop_elements(package_, extended_part_, "paraId", paras);
    const auto ids_part = related_part(package_, document_.part, "commentsIds");
    std::set<std::string> durable;
    if (const auto doc = parsed_part(package_, ids_part)) {
        for (const int index : doc->node(0).children) if (paras.count(attribute_of(doc->node(index), "paraId"))) durable.insert(attribute_of(doc->node(index), "durableId"));
    }
    drop_elements(package_, ids_part, "paraId", paras);
    drop_elements(package_, related_part(package_, document_.part, "commentsExtensible"), "durableId", durable);
}

std::string WordCommentEditor::finish(std::string body) {
    const auto doc = XmlDocument::parse(body);
    if (!doc) return body;
    const auto markers = markers_of(*doc);
    std::vector<XmlEdit> edits;
    for (const auto& id : removed_) {
        const auto found = markers.find(id);
        if (found == markers.end()) continue;
        if (found->second.start >= 0) edits.push_back(remove_node_edit(doc->node(found->second.start)));
        if (found->second.end >= 0) edits.push_back(remove_node_edit(doc->node(found->second.end)));
        if (found->second.reference >= 0) edits.push_back(remove_node_edit(doc->node(reference_run(*doc, found->second.reference))));
    }
    const auto& w = document_.prefix;
    for (const auto& [parent, id] : replies_) {
        const auto found = markers.find(parent);
        if (found == markers.end() || found->second.reference < 0) fail("comment " + parent + " is not in the body of the document, so it cannot be answered here");
        const auto mark = [&w, reply = id](const char* name) { return "<" + w + name + " " + w + "id=\"" + reply + "\"/>"; };
        const bool ranged = found->second.start >= 0 && found->second.end >= 0;
        if (ranged) edits.push_back({doc->node(found->second.start).end, doc->node(found->second.start).end, mark("commentRangeStart")});
        int last = found->second.reference; // 接在这一串已有的最后一条回复后面
        for (const auto& entry : thread(parent)) {
            const auto member = markers.find(entry.id);
            if (member != markers.end()) last = std::max(last, member->second.reference);
        }
        const auto at = doc->node(reference_run(*doc, last)).end;
        edits.push_back({at, at, (ranged ? mark("commentRangeEnd") : "") + reference(id)});
    }
    auto next = apply_xml_edits(body, std::move(edits));
    if (!next) fail("the comment does not fit the document's structure");
    const auto after = XmlDocument::parse(*next);
    if (after && !comments_part_.empty()) {
        const auto now = referenced(*after);
        std::set<std::string> orphans;
        for (const auto& id : referenced(*document_.doc)) if (!now.count(id)) orphans.insert(id);
        if (!orphans.empty()) erase(orphans);
    }
    return std::move(*next);
}

std::vector<std::string> restore_word_comments(Package& package, const std::string& main, const Package& before, const Package& after) {
    struct Kind { const char* relation; const char* element; const char* key; };
    constexpr Kind kKinds[]{{"comments", "comment", "id"}, {"commentsExtended", "commentEx", "paraId"},
                            {"commentsIds", "commentId", "paraId"}, {"commentsExtensible", "commentExtensible", "durableId"}};
    std::vector<std::string> parts;
    for (const auto& kind : kKinds) {
        const auto read = [&kind, &main](const Package& from) {
            std::map<std::string, std::string> out;
            const auto doc = parsed_part(from, related_part(from, main, kind.relation));
            if (!doc) return out;
            for (const int index : doc->children(0, kind.element)) out[attribute_of(doc->node(index), kind.key)] = node_xml(*doc, index);
            return out;
        };
        const auto part = related_part(package, main, kind.relation);
        if (!part.empty()) parts.push_back(part);
        const auto wanted = read(before);
        const auto expected = read(after);
        const auto now = read(package);
        const auto on = [](const std::map<std::string, std::string>& side, const std::string& id) {
            const auto found = side.find(id);
            return found == side.end() ? std::string{} : found->second;
        };
        std::map<std::string, std::string> changes;
        for (const auto* side : {&wanted, &expected}) {
            for (const auto& [id, xml] : *side) {
                if (on(wanted, id) == on(expected, id)) continue;
                if (on(now, id) != on(expected, id)) fail(kChangedAgain);
                changes[id] = on(wanted, id);
            }
        }
        if (changes.empty()) continue;
        const auto doc = parsed_part(package, part);
        if (!doc) fail(kChangedAgain);
        std::vector<XmlEdit> edits;
        std::string added;
        for (const int index : doc->children(0, kind.element)) {
            const auto found = changes.find(attribute_of(doc->node(index), kind.key));
            if (found == changes.end()) continue;
            edits.push_back({doc->node(index).begin, doc->node(index).end, found->second});
            changes.erase(found);
        }
        for (const auto& [id, xml] : changes) added += xml;
        auto next = apply_xml_edits(doc->text(), std::move(edits));
        if (!next) fail(kChangedAgain);
        if (!added.empty()) append_element(*next, added);
        package.write(part, std::move(*next));
    }
    return parts;
}

} // namespace acecode::documents

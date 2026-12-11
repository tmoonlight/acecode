#include "deck_merge.hpp"

#include "deck_text.hpp"
#include "pptx_check.hpp"
#include "pptx_package.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>
#include <vector>

namespace acecode::slides {
namespace {

struct SlidePieces {
    std::string head;                         // 第一个对象之前
    std::string tail;                         // 最后一个对象之后
    std::vector<std::string> order;           // 对象编号,按层叠顺序
    std::map<std::string, std::string> shapes;
};

// 把一页拆成「对象之外的部分」和一个个对象。编号重复或拆不开返回 nullopt。
std::optional<SlidePieces> split_slide(const std::string& xml) {
    const auto doc = XmlDocument::parse(xml);
    const int tree = doc ? doc->descendant(doc->root(), "spTree") : -1;
    if (tree < 0) return std::nullopt;
    static const std::set<std::string_view> kShapes{"sp", "pic", "cxnSp", "graphicFrame", "grpSp", "contentPart", "AlternateContent"};
    SlidePieces out;
    std::size_t begin = std::string::npos;
    std::size_t end = 0;
    for (const int child : doc->node(tree).children) {
        const auto& node = doc->node(child);
        if (!kShapes.count(node.local)) continue;
        const int names = doc->descendant(child, "cNvPr");
        const auto id = names < 0 ? std::string{} : doc->node(names).value("id");
        if (id.empty() || !out.shapes.emplace(id, node_xml(*doc, child)).second) return std::nullopt;
        out.order.push_back(id);
        begin = std::min(begin, node.begin);
        end = std::max(end, node.end);
    }
    if (out.order.empty()) {
        const int tail = doc->child(tree, "extLst");
        begin = end = tail < 0 ? doc->node(tree).close_begin : doc->node(tail).begin;
    }
    out.head = xml.substr(0, begin);
    out.tail = xml.substr(end);
    return out;
}

// 两边各加了一个对象,碰巧分到同一个编号:自己那个换成没用过的。
void renumber_additions(const SlidePieces& base, SlidePieces& mine, const SlidePieces& theirs) {
    int next = 1;
    for (const auto* slide : {&base, static_cast<const SlidePieces*>(&mine), &theirs}) {
        for (const auto& [id, xml] : slide->shapes) {
            const auto doc = XmlDocument::parse(xml);
            if (!doc) continue;
            for (const int node : doc->descendants(doc->root(), "cNvPr")) next = std::max(next, std::atoi(doc->node(node).value("id").c_str()) + 1);
        }
    }
    for (auto& id : mine.order) {
        const auto other = theirs.shapes.find(id);
        if (base.shapes.count(id) || other == theirs.shapes.end() || other->second == mine.shapes[id]) continue;
        const auto doc = XmlDocument::parse(mine.shapes[id]);
        if (!doc) continue;
        std::map<std::string, std::string> fresh; // 兼容写法里同一个编号出现两次
        std::vector<XmlEdit> edits;
        for (const int node : doc->descendants(doc->root(), "cNvPr")) {
            auto& number = fresh[doc->node(node).value("id")];
            if (number.empty()) number = std::to_string(next++);
            edits.push_back(set_attribute_edit(doc->node(node), "id", number));
        }
        auto xml = apply_xml_edits(mine.shapes[id], std::move(edits));
        if (!xml) continue;
        mine.shapes.erase(id);
        id = fresh[id];
        mine.shapes[id] = std::move(*xml);
    }
}

// 三方取值:只有一边改了就用那边的;两边改得一样也行。否则 ok 置假。
template <typename Value>
Value pick(const Value& base, const Value& mine, const Value& theirs, bool& ok) {
    if (mine == base || mine == theirs) return theirs;
    if (theirs != base) ok = false;
    return mine;
}

std::optional<std::string> merge_slide(const std::string& base, const std::string& mine, const std::string& theirs) {
    const auto a = split_slide(base);
    auto b = split_slide(mine);
    const auto c = split_slide(theirs);
    if (!a || !b || !c) return std::nullopt;
    renumber_additions(*a, *b, *c);
    bool ok = true;
    std::string out = pick(a->head, b->head, c->head, ok);
    const auto shape = [](const SlidePieces& slide, const std::string& id) {
        const auto found = slide.shapes.find(id);
        return found == slide.shapes.end() ? std::string{} : found->second;
    };
    // 层叠顺序:自己没动过顺序就用对方的,对方没动过就用自己的。
    const auto kept = [](const SlidePieces& slide, const SlidePieces& other) {
        std::vector<std::string> ids;
        for (const auto& id : slide.order) if (other.shapes.count(id)) ids.push_back(id);
        return ids;
    };
    const bool mine_moved = kept(*a, *b) != kept(*b, *a);
    const bool theirs_moved = kept(*a, *c) != kept(*c, *a);
    if (mine_moved && theirs_moved) return std::nullopt;
    const auto& lead = mine_moved ? *b : *c;
    const auto& follow = mine_moved ? *c : *b;
    auto order = lead.order;
    for (const auto& id : follow.order) if (!lead.shapes.count(id)) order.push_back(id);
    for (const auto& id : order) out += pick(shape(*a, id), shape(*b, id), shape(*c, id), ok);
    out += pick(a->tail, b->tail, c->tail, ok);
    if (!ok) return std::nullopt;
    return out;
}

bool is_slide(const std::string& part) {
    return part.rfind("ppt/slides/", 0) == 0 && part.find("/_rels/") == std::string::npos;
}

} // namespace

std::optional<std::string> merge_decks(const std::string& base, const std::string& mine, const std::string& theirs) {
    const auto a = PptxPackage::open(base);
    const auto b = PptxPackage::open(mine);
    const auto c = PptxPackage::open(theirs);
    if (!a || !b || !c) return std::nullopt;
    // 编辑器存盘时会给引擎写的文字补语言(tag_text_languages),而编辑器拿来比较的 base 和 mine 是它自己的字节,
    // 不带这些标记;三边先按同一规则补齐再比,补标记本身不算谁改了什么,否则接着改同一个文本框就会误报冲突。
    for (auto* package : {a.get(), b.get(), c.get()}) tag_text_languages(*package, nullptr);
    std::set<std::string> names;
    for (const auto* package : {a.get(), b.get(), c.get()}) for (auto& part : package->parts()) names.insert(std::move(part));
    for (const auto& name : names) {
        const auto old = a->read(name);
        const auto own = b->read(name);
        const auto other = c->read(name);
        if (own == old || own == other) continue;
        if (other == old) {
            if (own) c->write(name, *own);
            else c->remove(name);
            continue;
        }
        const auto merged = is_slide(name) && old && own && other ? merge_slide(*old, *own, *other) : std::nullopt;
        if (!merged) return std::nullopt;
        c->write(name, declare_prefixes(*merged));
    }
    return c->save();
}

} // namespace acecode::slides

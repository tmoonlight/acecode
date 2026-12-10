#include "pptx_check.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

namespace acecode::slides {
namespace {

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

// 一页独占的部件类型:PowerPoint 不接受两页指向同一份。图片、版式、主题可以共用,不在里面。
bool is_owned_by_one_slide(std::string_view type) {
    for (const auto kind : {"/chart", "/chartEx", "/diagramData", "/diagramLayout",
                            "/diagramQuickStyle", "/diagramColors", "/diagramDrawing"}) {
        if (ends_with(type, kind)) return true;
    }
    return false;
}

std::vector<std::string> slide_parts(const PptxPackage& package) {
    std::vector<std::string> out;
    for (auto& part : package.slides()) {
        if (!part.empty() && package.has(part)) out.push_back(std::move(part));
    }
    return out;
}

// ---- 动画 ----

// 动画里一个目标失效后要连根删掉的那一段:一个效果是带 presetID 的 cTn 所在的 par;
// 音视频节点自己就是一段。
int dead_effect_root(const XmlDocument& doc, int target, int timing) {
    for (int i = doc.node(target).parent; i >= 0 && i != timing; i = doc.node(i).parent) {
        const auto& node = doc.node(i);
        if (node.local == "video" || node.local == "audio") return i;
        if (node.local != "par") continue;
        const int head = doc.child(i, "cTn");
        if (head >= 0 && doc.node(head).attribute("presetID")) return i;
    }
    return -1;
}

bool drop_dead_animations(PptxPackage& package, const std::string& part) {
    const auto raw = package.read(part);
    if (!raw || raw->find("spTgt") == std::string::npos) return false;
    const auto doc = XmlDocument::parse(*raw);
    if (!doc) return false;
    const int timing = doc->child(doc->root(), "timing");
    if (timing < 0) return false;

    std::set<std::string> alive;
    for (const int index : doc->descendants(doc->root(), "cNvPr")) alive.insert(doc->node(index).value("id"));
    const auto is_dead_reference = [&doc, &alive](int index) {
        const auto* id = doc->node(index).attribute("spid");
        return id && !alive.count(xml_unescape(id->raw_value));
    };
    std::vector<int> dead;
    for (const int index : doc->descendants(timing, "spTgt")) {
        if (is_dead_reference(index)) dead.push_back(index);
    }
    if (dead.empty()) return false;

    std::vector<bool> gone(doc->nodes().size(), false);
    const auto is_gone = [&doc, &gone](int index) {
        for (int i = index; i >= 0; i = doc->node(i).parent) {
            if (gone[static_cast<std::size_t>(i)]) return true;
        }
        return false;
    };
    const auto all_children_gone = [&doc, &gone](int index) {
        const auto& children = doc->node(index).children;
        return std::all_of(children.begin(), children.end(),
            [&gone](int child) { return gone[static_cast<std::size_t>(child)]; });
    };
    bool whole = false;
    for (const int index : dead) {
        const int root = dead_effect_root(*doc, index, timing);
        if (root < 0) whole = true; // 认不出这一步动画的边界,宁可整页动画都不要,也不留下坏文件
        else gone[static_cast<std::size_t>(root)] = true;
    }
    for (const int list : doc->children(timing, "bldLst")) {
        for (const int item : doc->node(list).children) {
            if (is_dead_reference(item)) gone[static_cast<std::size_t>(item)] = true;
        }
        if (all_children_gone(list)) gone[static_cast<std::size_t>(list)] = true;
    }
    // 一次点击里的效果全没了,这次点击也要去掉;一层层往上收。
    for (bool again = true; again && !whole;) {
        again = false;
        for (const int list : doc->descendants(timing, "childTnLst")) {
            if (is_gone(list) || !all_children_gone(list)) continue;
            const int head = doc->node(list).parent;
            const int box = head < 0 ? -1 : doc->node(head).parent;
            if (box < 0 || box == timing || doc->node(box).local == "tnLst") {
                whole = true;
                break;
            }
            gone[static_cast<std::size_t>(box)] = true;
            again = true;
        }
    }
    const auto targets = doc->descendants(timing, "tgtEl");
    if (std::none_of(targets.begin(), targets.end(), [&is_gone](int index) { return !is_gone(index); })) {
        whole = true;
    }
    std::vector<XmlEdit> edits;
    if (whole) {
        edits.push_back(remove_node_edit(doc->node(timing)));
    } else {
        for (std::size_t i = 0; i < gone.size(); ++i) {
            if (gone[i]) edits.push_back(remove_node_edit(doc->node(static_cast<int>(i))));
        }
    }
    auto next = apply_xml_edits(*raw, std::move(edits));
    if (!next) return false;
    package.write(part, std::move(*next));
    return true;
}

// ---- 共用的图表 / SmartArt ----

std::string next_part_name(const PptxPackage& package, const std::string& part) {
    const auto dot = part.rfind('.');
    const std::string extension = dot == std::string::npos ? "" : part.substr(dot);
    std::string stem = dot == std::string::npos ? part : part.substr(0, dot);
    while (!stem.empty() && std::isdigit(static_cast<unsigned char>(stem.back()))) stem.pop_back();
    for (int n = 1;; ++n) {
        auto name = stem + std::to_string(n) + extension;
        if (!package.has(name)) return name;
    }
}

void register_content_type(PptxPackage& package, const std::string& from, const std::string& to) {
    const auto raw = package.read("[Content_Types].xml");
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return;
    for (const int index : doc->children(doc->root(), "Override")) {
        const auto& node = doc->node(index);
        if (node.value("PartName") != "/" + from) continue;
        // 照抄原来那条登记,只换部件名。
        auto copy = raw->substr(node.begin, node.end - node.begin);
        const auto* name = node.attribute("PartName");
        copy.replace(name->begin - node.begin, name->end - name->begin,
                     "PartName=\"/" + xml_escape_attribute(to) + "\"");
        if (auto next = apply_xml_edits(*raw, {{node.end, node.end, std::move(copy)}})) {
            package.write("[Content_Types].xml", std::move(*next));
        }
        return;
    }
    // 没有单独登记的靠扩展名默认类型(如内嵌的 xlsx),同扩展名不用再登记。
}

// 把 part 的关系表里某条指向改掉。
void retarget(PptxPackage& package, const std::string& part, const std::map<std::string, std::string>& targets) {
    const auto name = relationships_part(part);
    const auto raw = package.read(name);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) return;
    std::vector<XmlEdit> edits;
    for (const int index : doc->children(doc->root(), "Relationship")) {
        const auto& node = doc->node(index);
        const auto found = targets.find(node.value("Id"));
        if (found != targets.end()) {
            edits.push_back(set_attribute_edit(node, "Target", relative_target(part, found->second)));
        }
    }
    if (auto next = apply_xml_edits(*raw, std::move(edits))) package.write(name, std::move(*next));
}

bool give_each_slide_its_own_parts(PptxPackage& package) {
    std::map<std::string, std::string> owner;
    bool changed = false;
    for (const auto& slide : slide_parts(package)) {
        std::map<std::string, std::string> targets;
        std::map<std::string, std::string> copies; // 同一页里两处指向同一份时,也只复制一次
        for (const auto& link : package.relationships(slide)) {
            if (link.external || !is_owned_by_one_slide(link.type) || !package.has(link.target)) continue;
            const auto [it, first] = owner.emplace(link.target, slide);
            if (first || it->second == slide) continue;
            auto copy = copies.find(link.target);
            if (copy == copies.end()) {
                copy = copies.emplace(link.target, clone_part(package, link.target)).first;
                owner[copy->second] = slide;
            }
            targets[link.id] = copy->second;
        }
        if (targets.empty()) continue;
        retarget(package, slide, targets);
        changed = true;
    }
    return changed;
}

// ---- 检查 ----

void check_part(const PptxPackage& package, const std::string& part, std::vector<std::string>& problems) {
    const auto raw = package.read(part);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc) {
        problems.push_back("unreadable XML: " + part);
        return;
    }
    const auto links = package.relationships(part);
    std::set<std::string> ids;
    for (const auto& link : links) {
        ids.insert(link.id);
        if (!link.external && !package.has(link.target)) {
            problems.push_back("missing part: " + part + " -> " + link.target);
        }
    }
    const auto relation_prefix = doc->prefix_for(doc->root(),
        "http://schemas.openxmlformats.org/officeDocument/2006/relationships");
    for (std::size_t i = 0; i < doc->nodes().size(); ++i) {
        for (const auto& attribute : doc->node(static_cast<int>(i)).attributes) {
            const auto colon = attribute.name.find(':');
            if (colon == std::string_view::npos || attribute.raw_value.empty()) continue;
            const auto prefix = attribute.name.substr(0, colon);
            if (prefix != (relation_prefix ? std::string_view(*relation_prefix) : std::string_view("r"))) continue;
            if (!ids.count(xml_unescape(attribute.raw_value))) {
                problems.push_back("unknown relationship: " + part + " " + std::string(attribute.raw_value));
            }
        }
    }
}

void check_animations(const PptxPackage& package, const std::string& part, std::vector<std::string>& problems) {
    const auto raw = package.read(part);
    if (!raw || raw->find("spTgt") == std::string::npos) return;
    const auto doc = XmlDocument::parse(*raw);
    if (!doc) return;
    std::set<std::string> alive;
    for (const int index : doc->descendants(doc->root(), "cNvPr")) alive.insert(doc->node(index).value("id"));
    for (const int index : doc->descendants(doc->root(), "spTgt")) {
        const auto id = doc->node(index).value("spid");
        if (!alive.count(id)) problems.push_back("animation target is gone: " + part + " " + id);
    }
}

} // namespace

std::string clone_part(PptxPackage& package, const std::string& part) {
    const auto content = package.read(part);
    if (!content) return part;
    const auto to = next_part_name(package, part);
    package.write(to, *content);
    register_content_type(package, part, to);
    if (const auto links = package.read(relationships_part(part))) {
        const auto original = package.relationships(part);
        package.write(relationships_part(to), *links);
        std::map<std::string, std::string> targets;
        for (const auto& link : original) {
            if (!link.external && package.has(link.target)) targets[link.id] = clone_part(package, link.target);
        }
        retarget(package, to, targets);
    }
    return to;
}

bool repair_for_powerpoint(PptxPackage& package) {
    bool changed = give_each_slide_its_own_parts(package);
    for (const auto& slide : slide_parts(package)) changed = drop_dead_animations(package, slide) || changed;
    return changed;
}

std::vector<std::string> package_problems(const PptxPackage& package) {
    std::vector<std::string> problems;
    const auto main = package.presentation_part();
    if (main.empty()) return {"not a presentation"};
    check_part(package, main, problems);

    const auto types_raw = package.read("[Content_Types].xml");
    const auto types = types_raw ? XmlDocument::parse(*types_raw) : std::nullopt;
    if (!types) return {"unreadable XML: [Content_Types].xml"};
    std::set<std::string> overrides;
    for (const int index : types->children(types->root(), "Override")) {
        const auto name = types->node(index).value("PartName");
        if (!overrides.insert(name).second) problems.push_back("content type listed twice: " + name);
        if (name.size() > 1 && !package.has(name.substr(1))) problems.push_back("content type without part: " + name);
    }

    const auto slides = package.slides();
    if (slides.empty()) problems.push_back("presentation has no slides");
    std::set<std::string> seen;
    std::map<std::string, std::string> owner;
    for (const auto& slide : slides) {
        if (slide.empty() || !package.has(slide)) {
            problems.push_back("slide part is missing");
            continue;
        }
        if (!seen.insert(slide).second) problems.push_back("slide listed twice: " + slide);
        if (!overrides.count("/" + slide)) problems.push_back("slide has no content type: " + slide);
        check_part(package, slide, problems);
        check_animations(package, slide, problems);
        for (const auto& link : package.relationships(slide)) {
            if (link.external || !is_owned_by_one_slide(link.type)) continue;
            const auto [it, first] = owner.emplace(link.target, slide);
            if (!first && it->second != slide) problems.push_back("part shared by two slides: " + link.target);
        }
    }
    return problems;
}

PreparedPackage prepare_for_save(std::string bytes, const std::string& baseline) {
    PreparedPackage out;
    auto package = PptxPackage::open(std::move(bytes), &out.error);
    if (!package) return out;
    repair_for_powerpoint(*package);
    out.problems = package_problems(*package);
    if (!out.problems.empty()) {
        // 原文件本来就有的问题不算这次改出来的。页面增删会改部件编号,所以按「问题种类」的条数比。
        std::map<std::string, int> known;
        const auto kind = [](const std::string& problem) { return problem.substr(0, problem.find(':')); };
        if (const auto before = PptxPackage::open(baseline)) {
            for (const auto& problem : package_problems(*before)) ++known[kind(problem)];
        }
        std::vector<std::string> added;
        for (auto& problem : out.problems) {
            if (known[kind(problem)]-- > 0) continue;
            added.push_back(std::move(problem));
        }
        out.problems = std::move(added);
        if (!out.problems.empty()) return out;
    }
    auto saved = package->save(&out.error);
    if (saved) out.bytes = std::move(*saved);
    return out;
}

std::string main_east_asian_font(const PptxPackage& package) {
    // 主题字体:PowerPoint 对简体中文优先用 script="Hans" 的映射,其次才是 a:ea(2026-12-10 实测)。
    std::string major;
    std::string minor;
    for (const auto& link : package.relationships(package.presentation_part())) {
        if (link.external || !ends_with(link.type, "/theme")) continue;
        const auto raw = package.read(link.target);
        const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
        if (!doc) continue;
        const auto pick = [&doc](std::string_view group) {
            const int node = doc->descendant(doc->root(), group);
            for (const int font : doc->children(node, "font")) {
                if (doc->node(font).value("script") == "Hans") return doc->node(font).value("typeface");
            }
            const int ea = doc->child(node, "ea");
            return ea < 0 ? std::string{} : doc->node(ea).value("typeface");
        };
        major = pick("majorFont");
        minor = pick("minorFont");
        break;
    }
    std::map<std::string, std::size_t> used;
    for (const auto& slide : slide_parts(package)) {
        const auto raw = package.read(slide);
        const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
        if (!doc) continue;
        for (const int run : doc->descendants(doc->root(), "r")) {
            const int text = doc->child(run, "t");
            if (text < 0) continue;
            // 中日韩常用字在 UTF-8 里都是 E3..E9 开头的三字节。
            const auto content = doc->inner(text);
            const auto count = static_cast<std::size_t>(std::count_if(content.begin(), content.end(), [](char c) {
                const auto u = static_cast<unsigned char>(c);
                return u >= 0xE3 && u <= 0xE9;
            }));
            if (!count) continue;
            const int ea = doc->child(doc->child(run, "rPr"), "ea");
            const auto face = ea < 0 ? std::string{} : doc->node(ea).value("typeface");
            const auto& name = face.empty() || face == "+mn-ea" ? minor : face == "+mj-ea" ? major : face;
            if (!name.empty()) used[name] += count;
        }
    }
    const auto best = std::max_element(used.begin(), used.end(),
        [](const auto& a, const auto& b) { return a.second < b.second; });
    return best == used.end() ? minor : best->first;
}

} // namespace acecode::slides

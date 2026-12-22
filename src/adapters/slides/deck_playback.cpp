#include "deck_playback.hpp"

#include "ooxml/xml_spans.hpp"

#include <algorithm>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace acecode::slides {
namespace {

using nlohmann::json;

double number(const std::string& text, double fallback = 0) {
    if (text.empty()) return fallback;
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    return end == text.c_str() ? fallback : value;
}

// 千分之一个百分点、六万分之一度这类整数换成常用单位。
void put_scaled(json& out, const char* name, const std::string& text, double unit) {
    if (!text.empty()) out[name] = number(text) / unit;
}

// 一个时间节点(cTn)自己的开始延时。等单击的写作 indefinite,算 0。
double start_delay(const XmlDocument& doc, int timing) {
    const int conditions = doc.child(timing, "stCondLst");
    const int condition = conditions < 0 ? -1 : doc.child(conditions, "cond");
    return condition < 0 ? 0 : number(doc.node(condition).value("delay"));
}

// 播放节奏:时长、加速减速、来回、重复。写在动画上和写在单个属性上的是同一套。
void put_pace(json& out, const XmlDocument& doc, int timing) {
    const auto& node = doc.node(timing);
    if (const auto duration = node.value("dur"); !duration.empty() && duration != "indefinite") out["duration"] = number(duration);
    put_scaled(out, "accelerate", node.value("accel"), 100000);
    put_scaled(out, "decelerate", node.value("decel"), 100000);
    if (const auto reverse = node.value("autoRev"); reverse == "1" || reverse == "true") out["reverse"] = true;
    if (const auto repeat = node.value("repeatCount"); repeat == "indefinite") out["repeat"] = nullptr;
    else put_scaled(out, "repeat", repeat, 1000);
    if (const auto filter = node.value("tmFilter"); !filter.empty()) out["pace"] = filter;
    if (node.value("fill") == "hold") out["hold"] = true;
}

json point(const XmlDocument& doc, int parent, const char* name, double unit) {
    const int child = doc.child(parent, name);
    if (child < 0) return nullptr;
    return json::array({number(doc.node(child).value("x")) / unit, number(doc.node(child).value("y")) / unit});
}

std::string variant(const XmlDocument& doc, int holder) {
    for (const int child : doc.node(holder).children) {
        if (const auto value = doc.node(child).value("val"); !value.empty()) return value;
    }
    return {};
}

// 一条「某个属性怎么变」。不认识的(变颜色、播放声音)返回 null。
json read_behavior(const XmlDocument& doc, int node, int common) {
    const auto& element = doc.node(node);
    json out = json::object();
    if (element.local == "set") {
        out["type"] = "set";
        const int to = doc.child(node, "to");
        out["to"] = to < 0 ? std::string{} : variant(doc, to);
    } else if (element.local == "anim") {
        out["type"] = "value";
        for (const auto name : {"from", "to", "by"}) if (const auto value = element.value(name); !value.empty()) out[name] = value;
        json points = json::array();
        const int list = doc.child(node, "tavLst");
        if (list >= 0) {
            for (const int item : doc.children(list, "tav")) {
                const int value = doc.child(item, "val");
                json entry{{"at", number(doc.node(item).value("tm")) / 100000}, {"value", value < 0 ? std::string{} : variant(doc, value)}};
                if (const auto formula = doc.node(item).value("fmla"); !formula.empty()) entry["formula"] = formula;
                points.push_back(std::move(entry));
            }
        }
        if (!points.empty()) out["points"] = std::move(points);
        if (element.value("calcmode") == "discrete") out["discrete"] = true;
    } else if (element.local == "animEffect") {
        out["type"] = "filter";
        out["filter"] = element.value("filter");
        out["out"] = element.value("transition") == "out";
        if (const auto settings = element.value("prLst"); !settings.empty()) out["settings"] = settings;
    } else if (element.local == "animScale") {
        out["type"] = "scale";
        for (const auto name : {"from", "to", "by"}) if (auto value = point(doc, node, name, 100000); !value.is_null()) out[name] = std::move(value);
    } else if (element.local == "animRot") {
        out["type"] = "rotate";
        for (const auto name : {"from", "to", "by"}) put_scaled(out, name, element.value(name), 60000);
    } else if (element.local == "animMotion") {
        out["type"] = "motion";
        out["path"] = element.value("path");
    } else {
        return nullptr;
    }
    const int names = doc.child(common, "attrNameLst");
    const int name = names < 0 ? -1 : doc.child(names, "attrName");
    if (name >= 0) out["attribute"] = doc.text_of(name);
    const int timing = doc.child(common, "cTn");
    if (timing >= 0) {
        out["start"] = start_delay(doc, timing);
        put_pace(out, doc, timing);
    }
    return out;
}

// 动画的对象。整个对象、其中几段文字;图表的一个系列、SmartArt 的一块记作 part。
bool put_target(json& effect, const XmlDocument& doc, int common) {
    const int holder = doc.child(common, "tgtEl");
    const int target = holder < 0 ? -1 : doc.child(holder, "spTgt");
    if (target < 0) return false;
    effect["shape"] = std::atoi(doc.node(target).value("spid").c_str());
    const int text = doc.child(target, "txEl");
    const int range = text < 0 ? -1 : doc.child(text, "pRg");
    if (range >= 0) {
        effect["paragraphs"] = json::array({std::atoi(doc.node(range).value("st").c_str()), std::atoi(doc.node(range).value("end").c_str())});
    } else if (text >= 0 || doc.child(target, "graphicEl") >= 0 || doc.child(target, "oleChartEl") >= 0 || doc.child(target, "subSp") >= 0) {
        effect["part"] = true;
    }
    return true;
}

void collect_effects(const XmlDocument& doc, int timing, double base, json& effects) {
    const auto kind = doc.node(timing).value("presetClass");
    const double start = base + start_delay(doc, timing);
    const int children = doc.child(timing, "childTnLst");
    if (children < 0) return;
    json effect{{"start", start}, {"kind", kind}, {"behaviors", json::array()}};
    for (const int child : doc.node(children).children) {
        const auto local = doc.node(child).local;
        if (local == "par" || local == "seq" || local == "excl") {
            const int inner = doc.child(child, "cTn");
            if (inner >= 0) collect_effects(doc, inner, start, effects);
            continue;
        }
        const int common = doc.child(child, "cBhvr");
        if (common < 0 || kind.empty()) continue;
        if (!effect.contains("shape") && !put_target(effect, doc, common)) continue;
        if (auto behavior = read_behavior(doc, child, common); !behavior.is_null()) effect["behaviors"].push_back(std::move(behavior));
    }
    if (!effect.contains("shape")) return;
    put_pace(effect, doc, timing);
    effects.push_back(std::move(effect));
}

json read_steps(const XmlDocument& doc) {
    json steps = json::array();
    const int root = doc.child(doc.root(), "timing");
    if (root < 0) return steps;
    int sequence = -1;
    for (const int node : doc.descendants(root, "cTn")) if (doc.node(node).value("nodeType") == "mainSeq") sequence = node;
    const int list = sequence < 0 ? -1 : doc.child(sequence, "childTnLst");
    if (list < 0) return steps;
    for (const int child : doc.children(list, "par")) {
        const int timing = doc.child(child, "cTn");
        if (timing < 0) continue;
        // 除了「等单击」还写着「主序列开始时」的,是进入页面就自己播的那一步。
        bool automatic = false;
        if (const int conditions = doc.child(timing, "stCondLst"); conditions >= 0) {
            for (const int condition : doc.children(conditions, "cond")) automatic |= doc.node(condition).value("delay") != "indefinite";
        }
        json effects = json::array();
        const int groups = doc.child(timing, "childTnLst");
        if (groups >= 0) {
            for (const int group : doc.children(groups, "par")) {
                if (const int inner = doc.child(group, "cTn"); inner >= 0) collect_effects(doc, inner, 0, effects);
            }
        }
        if (!effects.empty()) steps.push_back({{"auto", automatic}, {"effects", std::move(effects)}});
    }
    return steps;
}

json read_transition(const XmlDocument& doc) {
    int found = doc.child(doc.root(), "transition");
    if (found < 0) {
        // 新版效果写在兼容写法里:前一份完整(带准确时长),后一份给旧版本。
        for (const int alternate : doc.children(doc.root(), "AlternateContent")) {
            const int choice = doc.child(alternate, "Choice");
            if (choice >= 0 && found < 0) found = doc.child(choice, "transition");
        }
    }
    if (found < 0) return nullptr;
    const auto& node = doc.node(found);
    const auto speed = node.value("spd");
    json out{{"kind", "none"}, {"attributes", json::object()}, {"duration", speed == "slow" ? 1000 : speed == "med" ? 750 : 500},
             {"click", node.value("advClick") != "0" && node.value("advClick") != "false"}, {"after", nullptr}};
    for (const auto& attribute : node.attributes) {
        const auto colon = attribute.name.find(':');
        if (colon != std::string_view::npos && attribute.name.substr(colon + 1) == "dur") out["duration"] = number(xml_unescape(attribute.raw_value));
    }
    if (const auto after = node.value("advTm"); !after.empty()) out["after"] = number(after);
    for (const int child : node.children) {
        const auto& effect = doc.node(child);
        if (effect.local == "sndAc" || effect.local == "extLst") continue;
        out["kind"] = std::string(effect.local);
        for (const auto& attribute : effect.attributes) {
            if (attribute.name.substr(0, 5) != "xmlns") out["attributes"][std::string(attribute.name)] = xml_unescape(attribute.raw_value);
        }
        break;
    }
    return out;
}

} // namespace

json deck_playback(const PptxPackage& package) {
    json out = json::array();
    for (const auto& part : package.slides()) {
        json slide{{"part", part}, {"hidden", false}, {"transition", nullptr}, {"steps", json::array()}};
        const auto raw = package.read(part);
        if (const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt) {
            const auto show = doc->node(doc->root()).value("show");
            slide["hidden"] = show == "0" || show == "false";
            slide["transition"] = read_transition(*doc);
            slide["steps"] = read_steps(*doc);
        }
        out.push_back(std::move(slide));
    }
    return out;
}

} // namespace acecode::slides

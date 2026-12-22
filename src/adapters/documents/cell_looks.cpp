#include "cell_looks.hpp"

#include "cell_styles.hpp"
#include "ooxml/xml_spans.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include <optional>
#include <string_view>
#include <vector>

namespace acecode::documents {
namespace {

using namespace acecode::ooxml;
using nlohmann::json;

// 老文件用序号写颜色,前 8 个是重复的基本色,从 8 开始才是 56 色的调色板。
constexpr std::string_view kPalette =
    "000000FFFFFFFF000000FF000000FFFFFF00FF00FF00FFFF000000FFFFFFFF000000FF000000FFFFFF00FF00FF00FFFF"
    "800000008000000080808000800080008080C0C0C08080809999FF993366FFFFCCCCFFFF660066FF80800066CCCCCCFF"
    "000080FF00FFFFFF0000FFFF8000808000000080800000FF00CCFFCCFFFFCCFFCCFFFF9999CCFFFF99CCCC99FFFFCC99"
    "3366FF33CCCC99CC00FFCC00FF9900FF6600666699969696003366339966003300333300993300993366333399333333";

std::optional<XmlDocument> linked_xml(const Package& package, const std::string& part, std::string_view kind) {
    for (const auto& link : package.relationships(part)) {
        if (link.external || link.type.size() < kind.size() || std::string_view(link.type).substr(link.type.size() - kind.size()) != kind) continue;
        auto raw = package.read(link.target);
        return raw ? XmlDocument::parse(std::move(*raw)) : std::nullopt;
    }
    return std::nullopt;
}

int number_of(const XmlNode& node, std::string_view name) { return std::atoi(node.value(name).c_str()); }
bool is_on(const std::string& value) { return value != "0" && value != "false"; }

// 深浅调整按 HLS 的亮度算。Excel 用整数算,结果会差几级,看不出来。
std::string tinted(const std::string& rgb, double tint) {
    if (rgb.size() != 6 || tint == 0 || !(std::fabs(tint) <= 1)) return rgb;
    double channel[3];
    for (int i = 0; i < 3; ++i) channel[i] = std::strtol(rgb.substr(static_cast<std::size_t>(i) * 2, 2).c_str(), nullptr, 16) / 255.0;
    const double high = std::max({channel[0], channel[1], channel[2]});
    const double low = std::min({channel[0], channel[1], channel[2]});
    const double span = high - low;
    double light = (high + low) / 2;
    const double saturation = span == 0 ? 0 : light <= 0.5 ? span / (high + low) : span / (2 - high - low);
    double hue = 0;
    if (span > 0) {
        if (high == channel[0]) hue = (channel[1] - channel[2]) / span;
        else if (high == channel[1]) hue = 2 + (channel[2] - channel[0]) / span;
        else hue = 4 + (channel[0] - channel[1]) / span;
        hue /= 6;
        if (hue < 0) hue += 1;
    }
    light = tint < 0 ? light * (1 + tint) : light * (1 - tint) + tint;
    const double top = light <= 0.5 ? light * (1 + saturation) : light + saturation - light * saturation;
    const double base = 2 * light - top;
    const auto part = [top, base](double at) {
        at -= std::floor(at);
        if (at < 1.0 / 6) return base + (top - base) * 6 * at;
        if (at < 0.5) return top;
        if (at < 2.0 / 3) return base + (top - base) * (2.0 / 3 - at) * 6;
        return base;
    };
    constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (const double at : {hue + 1.0 / 3, hue, hue - 1.0 / 3}) {
        const int value = std::clamp(static_cast<int>(std::lround(part(at) * 255)), 0, 255);
        out += {kHex[value / 16], kHex[value % 16]};
    }
    return out;
}

class Looks {
public:
    Looks(const Package& package, const std::string& workbook_part) : styles_(linked_xml(package, workbook_part, "/styles")) {
        if (!styles_) return;
        if (const auto theme = linked_xml(package, workbook_part, "/theme")) read_theme(*theme);
        for (const int item : styles_->children(styles_->child(styles_->child(0, "colors"), "indexedColors"), "rgbColor")) {
            palette_.push_back(last_six(styles_->node(item).value("rgb")));
        }
        fonts_ = styles_->children(styles_->child(0, "fonts"), "font");
        fills_ = styles_->children(styles_->child(0, "fills"), "fill");
        borders_ = styles_->children(styles_->child(0, "borders"), "border");
    }

    json all() const {
        json out = json::array();
        if (!styles_) return out;
        const StyleBook book(styles_->text());
        int index = 0;
        for (const int item : styles_->children(styles_->child(0, "cellXfs"), "xf")) {
            const auto& node = styles_->node(item);
            json look = json::object();
            // 这两个内置格式的样子跟着系统地区变,预览一律年月日。
            const int id = number_of(node, "numFmtId");
            const auto& code = book.number_format(index++);
            if (id == 14) look["format"] = "yyyy/m/d";
            else if (id == 22) look["format"] = "yyyy/m/d h:mm";
            else if (code != "General") look["format"] = code;
            add_font(look, pick(fonts_, number_of(node, "fontId")));
            if (const auto fill = fill_color(pick(fills_, number_of(node, "fillId"))); !fill.empty()) look["fill"] = "#" + fill;
            add_border(look, pick(borders_, number_of(node, "borderId")));
            add_alignment(look, styles_->child(item, "alignment"));
            out.push_back(std::move(look));
        }
        return out;
    }

private:
    static std::string last_six(const std::string& text) {
        const auto six = text.size() >= 6 ? text.substr(text.size() - 6) : std::string{};
        return six.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos ? six : std::string{};
    }

    static int pick(const std::vector<int>& items, int index) {
        return index >= 0 && index < static_cast<int>(items.size()) ? items[static_cast<std::size_t>(index)] : -1;
    }

    void read_theme(const XmlDocument& doc) {
        const auto schemes = doc.descendants(0, "clrScheme");
        if (schemes.empty()) return;
        // 序号里浅色在前、深色在后,与主题里写的先后正好相反。
        for (const auto* name : {"lt1", "dk1", "lt2", "dk2", "accent1", "accent2", "accent3", "accent4", "accent5", "accent6", "hlink", "folHlink"}) {
            const int entry = doc.child(schemes.front(), name);
            const auto& children = entry < 0 ? doc.node(0).children : doc.node(entry).children;
            const auto* color = entry < 0 || children.empty() ? nullptr : &doc.node(children.front());
            theme_.push_back(!color ? std::string{} : last_six(color->local == "sysClr" ? color->value("lastClr") : color->value("val")));
        }
    }

    // 没写颜色、写的是「自动」或认不出时是空串。
    std::string color(int item) const {
        if (item < 0) return {};
        const auto& node = styles_->node(item);
        std::string out;
        if (node.attribute("rgb")) out = last_six(node.value("rgb"));
        else if (node.attribute("theme")) {
            const int index = number_of(node, "theme");
            if (index >= 0 && index < static_cast<int>(theme_.size())) out = theme_[static_cast<std::size_t>(index)];
        } else if (node.attribute("indexed")) {
            const int index = number_of(node, "indexed");
            if (index >= 0 && index < static_cast<int>(palette_.size())) out = palette_[static_cast<std::size_t>(index)];
            else if (index >= 0 && static_cast<std::size_t>(index) < kPalette.size() / 6) out = kPalette.substr(static_cast<std::size_t>(index) * 6, 6);
        }
        return tinted(out, std::atof(node.value("tint").c_str()));
    }

    void add_font(json& look, int font) const {
        if (font < 0) return;
        const auto on = [this, font](std::string_view name) {
            const int item = styles_->child(font, name);
            return item >= 0 && is_on(styles_->node(item).value("val")) && styles_->node(item).value("val") != "none";
        };
        for (const auto& [name, key] : {std::pair{"b", "bold"}, {"i", "italic"}, {"u", "underline"}, {"strike", "strike"}}) if (on(name)) look[key] = true;
        if (const int size = styles_->child(font, "sz"); size >= 0) {
            if (const double points = std::atof(styles_->node(size).value("val").c_str()); points > 0 && points < 410) look["size"] = points;
        }
        if (const int name = styles_->child(font, "name"); name >= 0) look["font"] = styles_->node(name).value("val");
        if (const auto text = color(styles_->child(font, "color")); !text.empty() && text != "000000") look["color"] = "#" + text;
    }

    std::string fill_color(int fill) const {
        if (const int pattern = styles_->child(fill, "patternFill"); pattern >= 0) {
            const auto type = styles_->node(pattern).value("patternType");
            if (type.empty() || type == "none") return {};
            const auto front = color(styles_->child(pattern, "fgColor"));
            return type == "solid" ? front : color(styles_->child(pattern, "bgColor"));
        }
        // 渐变画不了,用第一个颜色。
        const auto stops = styles_->children(styles_->child(fill, "gradientFill"), "stop");
        return stops.empty() ? std::string{} : color(styles_->child(stops.front(), "color"));
    }

    void add_border(json& look, int border) const {
        if (border < 0) return;
        for (const auto* side : {"top", "right", "bottom", "left"}) {
            int item = styles_->child(border, side);
            if (item < 0 && (*side == 'l' || *side == 'r')) item = styles_->child(border, *side == 'l' ? "start" : "end");
            const auto style = item < 0 ? std::string{} : styles_->node(item).value("style");
            if (style.empty() || style == "none") continue;
            const auto line = color(styles_->child(item, "color"));
            look["border"][side] = {style, "#" + (line.empty() ? "000000" : line)};
        }
    }

    void add_alignment(json& look, int alignment) const {
        if (alignment < 0) return;
        const auto& node = styles_->node(alignment);
        const auto across = node.value("horizontal");
        if (across == "center" || across == "centerContinuous") look["align"] = "center";
        else if (across == "left" || across == "right") look["align"] = across;
        const auto down = node.value("vertical");
        if (down == "top" || down == "center") look["vertical"] = down;
        const auto wrap = node.value("wrapText");
        if (!wrap.empty() && is_on(wrap)) look["wrap"] = true;
    }

    std::optional<XmlDocument> styles_;
    std::vector<std::string> theme_;
    std::vector<std::string> palette_;
    std::vector<int> fonts_;
    std::vector<int> fills_;
    std::vector<int> borders_;
};

} // namespace

json cell_looks(const Package& package, const std::string& workbook_part) { return Looks(package, workbook_part).all(); }

} // namespace acecode::documents

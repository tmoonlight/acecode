#include "deck_template.hpp"

#include "pptx_package.hpp"

#include <algorithm>
#include <utility>

namespace acecode::slides {
namespace {

constexpr const char* kXmlHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
constexpr const char* kNamespaces =
    " xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\""
    " xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\""
    " xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\"";
constexpr const char* kTreeHead =
    "<p:spTree><p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr><a:xfrm>"
    "<a:off x=\"0\" y=\"0\"/><a:ext cx=\"0\" cy=\"0\"/><a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"0\" cy=\"0\"/></a:xfrm></p:grpSpPr>";
constexpr const char* kRelations = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/";
constexpr int kPixel = 9525;

// 位置和大小都按 1280 x 720 的像素写。
struct Box {
    int x, y, w, h;
};

struct Holder {
    const char* type;        // 空串是「内容」占位符
    int index;               // -1 表示不写 idx
    const char* name;
    Box box;
    const char* prompt;
    std::string body;        // bodyPr 的属性和子元素
    std::string list_style;  // lstStyle 的内容
};

struct Layout {
    const char* type;        // 空串不写
    const char* name;
    bool cover = false;      // 封面类:bold_cover 的主题用整页深色底
    std::vector<Holder> holders;
    std::string shapes;      // 装饰
};

std::string transform(const Box& box) {
    return "<a:xfrm><a:off x=\"" + std::to_string(box.x * kPixel) + "\" y=\"" + std::to_string(box.y * kPixel) +
           "\"/><a:ext cx=\"" + std::to_string(box.w * kPixel) + "\" cy=\"" + std::to_string(box.h * kPixel) + "\"/></a:xfrm>";
}

std::string level(int number, int size, const char* color, bool bold, const char* align, bool bullet) {
    const auto n = std::to_string(number);
    const int indent = bullet ? 22 * kPixel : 0;
    const int left = (number - 1) * 28 * kPixel + indent;
    return "<a:lvl" + n + "pPr marL=\"" + std::to_string(left) + "\" indent=\"" + std::to_string(-indent) + "\" algn=\"" + align +
           "\" defTabSz=\"914400\" rtl=\"0\" eaLnBrk=\"1\" latinLnBrk=\"0\" hangingPunct=\"1\"><a:lnSpc><a:spcPct val=\"110000\"/></a:lnSpc>"
           "<a:spcBef><a:spcPts val=\"" + std::to_string(number == 1 ? 900 : 500) + "\"/></a:spcBef>" +
           (bullet ? std::string("<a:buClr><a:schemeClr val=\"accent1\"/></a:buClr><a:buFont typeface=\"Arial\"/><a:buChar char=\"&#8226;\"/>")
                   : std::string("<a:buNone/>")) +
           "<a:defRPr sz=\"" + std::to_string(size * 100) + "\" b=\"" + (bold ? "1" : "0") +
           "\" kern=\"1200\"><a:solidFill><a:schemeClr val=\"" + color +
           "\"/></a:solidFill><a:latin typeface=\"+mn-lt\"/><a:ea typeface=\"+mn-ea\"/><a:cs typeface=\"+mn-cs\"/></a:defRPr></a:lvl" + n + "pPr>";
}

// 版式里单个占位符的字号、颜色;其余沿用母版。
std::string override_level(int size, const char* color, bool bold, const char* align) {
    return "<a:lvl1pPr marL=\"0\" indent=\"0\" algn=\"" + std::string(align) + "\"><a:buNone/><a:defRPr sz=\"" +
           std::to_string(size * 100) + "\" b=\"" + (bold ? "1" : "0") + "\"><a:solidFill><a:schemeClr val=\"" + color +
           "\"/></a:solidFill></a:defRPr></a:lvl1pPr>";
}

std::string body_properties(const char* anchor) {
    return " vert=\"horz\" lIns=\"0\" tIns=\"0\" rIns=\"0\" bIns=\"0\" rtlCol=\"0\" anchor=\"" + std::string(anchor) +
           "\"><a:normAutofit/>";
}

std::string holder_xml(const Holder& holder, int id) {
    std::string attributes;
    if (*holder.type) attributes += " type=\"" + std::string(holder.type) + "\"";
    if (holder.index >= 0) attributes += " idx=\"" + std::to_string(holder.index) + "\"";
    return "<p:sp><p:nvSpPr><p:cNvPr id=\"" + std::to_string(id) + "\" name=\"" + holder.name +
           "\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph" + attributes + "/></p:nvPr></p:nvSpPr><p:spPr>" +
           transform(holder.box) + "</p:spPr><p:txBody><a:bodyPr" + (holder.body.empty() ? std::string(">") : holder.body) +
           "</a:bodyPr><a:lstStyle>" + holder.list_style + "</a:lstStyle><a:p><a:r><a:rPr lang=\"zh-CN\"/><a:t>" + holder.prompt +
           "</a:t></a:r></a:p></p:txBody></p:sp>";
}

std::string number_holder(int id) {
    return "<p:sp><p:nvSpPr><p:cNvPr id=\"" + std::to_string(id) +
           "\" name=\"页码\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"sldNum\" sz=\"quarter\" idx=\"12\"/></p:nvPr>"
           "</p:nvSpPr><p:spPr>" + transform({1080, 668, 120, 28}) + "</p:spPr><p:txBody><a:bodyPr" + body_properties("ctr") +
           "</a:bodyPr><a:lstStyle>" + override_level(11, "tx2", false, "r") +
           "</a:lstStyle><a:p><a:fld id=\"{B6F15528-21DE-4FAA-801E-634DDDAF4B2B}\" type=\"slidenum\"><a:rPr lang=\"zh-CN\"/><a:t>‹#›</a:t></a:fld>"
           "<a:endParaRPr lang=\"zh-CN\"/></a:p></p:txBody></p:sp>";
}

std::string decoration(int id, const Box& box, const char* color) {
    return "<p:sp><p:nvSpPr><p:cNvPr id=\"" + std::to_string(id) + "\" name=\"装饰 " + std::to_string(id) +
           "\"/><p:cNvSpPr/><p:nvPr userDrawn=\"1\"/></p:nvSpPr><p:spPr>" + transform(box) +
           "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom><a:solidFill><a:schemeClr val=\"" + color +
           "\"/></a:solidFill><a:ln><a:noFill/></a:ln></p:spPr><p:txBody><a:bodyPr/><a:lstStyle/><a:p><a:endParaRPr lang=\"zh-CN\"/></a:p>"
           "</p:txBody></p:sp>";
}

std::vector<Layout> make_layouts(const DeckTheme& theme) {
    // 封面是深色底时文字反白;深色主题本来就是浅色字。
    const bool inverted = theme.bold_cover && !theme.dark;
    const char* cover_text = inverted ? "bg1" : "tx1";
    const char* cover_soft = inverted ? "bg2" : "tx2";
    const Box title{80, 44, 1120, 84};
    const Box content{80, 156, 1120, 488};
    const auto top = body_properties("t");
    const auto middle = body_properties("ctr");
    const auto bottom = body_properties("b");
    const Holder heading{"title", -1, "标题", title, "单击添加标题", {}, {}};
    std::vector<Layout> out;
    out.push_back({"title", "标题幻灯片", true,
        {{"ctrTitle", -1, "标题", {96, 196, 1088, 168}, "单击添加标题", bottom, override_level(50, cover_text, true, "l")},
         {"subTitle", 1, "副标题", {96, 408, 1088, 96}, "单击添加副标题", top, override_level(22, cover_soft, false, "l")}},
        decoration(20, {96, 382, 96, 6}, "accent1")});
    out.push_back({"obj", "标题和内容", false, {heading, {"", 1, "内容", content, "单击添加文字", top, {}}}, {}});
    out.push_back({"secHead", "节标题", true,
        {{"title", -1, "标题", {96, 236, 1088, 120}, "单击添加标题", bottom, override_level(42, cover_text, true, "l")},
         {"body", 1, "说明", {96, 396, 1088, 96}, "单击添加文字", top, override_level(20, cover_soft, false, "l")}},
        decoration(20, {96, 372, 64, 6}, "accent1")});
    out.push_back({"twoObj", "两栏内容", false,
        {heading, {"", 1, "左侧内容", {80, 156, 540, 488}, "单击添加文字", top, {}},
         {"", 2, "右侧内容", {660, 156, 540, 488}, "单击添加文字", top, {}}}, {}});
    out.push_back({"twoTxTwoObj", "比较", false,
        {heading, {"body", 1, "左侧标题", {80, 156, 540, 44}, "单击添加文字", middle, override_level(20, "accent1", true, "l")},
         {"", 2, "左侧内容", {80, 212, 540, 432}, "单击添加文字", top, {}},
         {"body", 3, "右侧标题", {660, 156, 540, 44}, "单击添加文字", middle, override_level(20, "accent2", true, "l")},
         {"", 4, "右侧内容", {660, 212, 540, 432}, "单击添加文字", top, {}}}, {}});
    out.push_back({"", "三个重点", false,
        {heading, {"body", 10, "重点一", {80, 236, 346, 120}, "00", bottom, override_level(60, "accent1", true, "l")},
         {"body", 11, "说明一", {80, 376, 346, 220}, "单击添加文字", top, override_level(20, "tx1", false, "l")},
         {"body", 12, "重点二", {467, 236, 346, 120}, "00", bottom, override_level(60, "accent1", true, "l")},
         {"body", 13, "说明二", {467, 376, 346, 220}, "单击添加文字", top, override_level(20, "tx1", false, "l")},
         {"body", 14, "重点三", {854, 236, 346, 120}, "00", bottom, override_level(60, "accent1", true, "l")},
         {"body", 15, "说明三", {854, 376, 346, 220}, "单击添加文字", top, override_level(20, "tx1", false, "l")}}, {}});
    out.push_back({"picTx", "图片和文字", false,
        {{"title", -1, "标题", {700, 120, 500, 110}, "单击添加标题", bottom, {}},
         {"pic", 1, "图片", {0, 0, 620, 720}, "单击图标添加图片", {}, override_level(16, "tx2", false, "ctr")},
         {"body", 2, "文字", {700, 256, 500, 380}, "单击添加文字", top, override_level(20, "tx1", false, "l")}}, {}});
    out.push_back({"", "引用", true,
        {{"body", 1, "引用", {140, 180, 1000, 260}, "单击添加文字", middle, override_level(34, cover_text, false, "l")},
         {"body", 2, "出处", {140, 468, 1000, 48}, "单击添加文字", top, override_level(18, cover_soft, false, "l")}},
        decoration(20, {96, 188, 8, 244}, "accent1")});
    out.push_back({"titleOnly", "仅标题", false, {heading}, {}});
    out.push_back({"blank", "空白", false, {}, {}});
    return out;
}

std::string color(const char* name, const std::string& rgb, const std::string& prefix) {
    return "<" + prefix + name + "><" + prefix + "srgbClr val=\"" + rgb + "\"/></" + prefix + name + ">";
}

std::string theme_xml(const DeckTheme& theme) {
    // 填充、线条、效果各给三档:规范要求恰好三个。不用渐变和阴影,新画的形状是平的。
    const std::string fill = "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>";
    std::string lines;
    for (const auto* width : {"6350", "12700", "19050"}) {
        lines += "<a:ln w=\"" + std::string(width) + "\" cap=\"flat\" cmpd=\"sng\" algn=\"ctr\">" + fill + "<a:prstDash val=\"solid\"/></a:ln>";
    }
    const std::string effect = "<a:effectStyle><a:effectLst/></a:effectStyle>";
    return std::string(kXmlHead) + "<a:theme xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" name=\"" + theme.name +
           "\"><a:themeElements>" + color_scheme_xml(theme, "a:") + font_scheme_xml(theme, "a:") + "<a:fmtScheme name=\"" + theme.name +
           "\"><a:fillStyleLst>" + fill + fill + fill + "</a:fillStyleLst><a:lnStyleLst>" + lines + "</a:lnStyleLst><a:effectStyleLst>" +
           effect + effect + effect + "</a:effectStyleLst><a:bgFillStyleLst>" + fill + fill + fill +
           "</a:bgFillStyleLst></a:fmtScheme></a:themeElements><a:objectDefaults/><a:extraClrSchemeLst/></a:theme>";
}

std::string background(const char* color) {
    return "<p:bg><p:bgPr><a:solidFill><a:schemeClr val=\"" + std::string(color) + "\"/></a:solidFill><a:effectLst/></p:bgPr></p:bg>";
}

std::string master_xml(const DeckTheme& theme, std::size_t layouts) {
    const Holder title{"title", -1, "标题", {80, 44, 1120, 84}, "单击编辑标题", body_properties("ctr"), {}};
    const Holder body{"body", 1, "正文", {80, 156, 1120, 488}, "单击编辑文字", body_properties("t"), {}};
    std::string ids;
    for (std::size_t i = 0; i < layouts; ++i) {
        ids += "<p:sldLayoutId id=\"" + std::to_string(2147483649u + i) + "\" r:id=\"rId" + std::to_string(i + 1) + "\"/>";
    }
    const int sizes[] = {24, 20, 18, 16, 16, 16, 16, 16, 16};
    std::string body_levels;
    std::string other_levels;
    for (int i = 0; i < 9; ++i) {
        body_levels += level(i + 1, sizes[i], "tx1", false, "l", true);
        other_levels += level(i + 1, 18, "tx1", false, "l", false);
    }
    auto heading = level(1, 34, "tx1", true, "l", false);
    // 标题用标题字体,别的沿用同一套写法。
    for (const auto& [from, to] : {std::pair<std::string, std::string>{"+mn-lt", "+mj-lt"}, {"+mn-ea", "+mj-ea"}, {"+mn-cs", "+mj-cs"}}) {
        heading.replace(heading.find(from), from.size(), to);
    }
    const std::string map = theme.dark
        ? "bg1=\"dk1\" tx1=\"lt1\" bg2=\"dk2\" tx2=\"lt2\"" : "bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\"";
    return std::string(kXmlHead) + "<p:sldMaster" + kNamespaces + "><p:cSld>" + background("bg1") + kTreeHead + holder_xml(title, 2) +
           holder_xml(body, 3) + number_holder(4) + "</p:spTree></p:cSld><p:clrMap " + map +
           " accent1=\"accent1\" accent2=\"accent2\" accent3=\"accent3\" accent4=\"accent4\" accent5=\"accent5\" accent6=\"accent6\""
           " hlink=\"hlink\" folHlink=\"folHlink\"/><p:sldLayoutIdLst>" + ids + "</p:sldLayoutIdLst><p:txStyles><p:titleStyle>" + heading +
           "</p:titleStyle><p:bodyStyle>" + body_levels + "</p:bodyStyle><p:otherStyle>" + other_levels +
           "</p:otherStyle></p:txStyles></p:sldMaster>";
}

std::string layout_xml(const DeckTheme& theme, const Layout& layout) {
    std::string shapes = layout.shapes;
    int id = 2;
    for (const auto& holder : layout.holders) shapes += holder_xml(holder, id++);
    const bool cover = layout.cover && theme.bold_cover && !theme.dark;
    if (!layout.cover) shapes += number_holder(id);
    return std::string(kXmlHead) + "<p:sldLayout" + kNamespaces +
           (*layout.type ? " type=\"" + std::string(layout.type) + "\" preserve=\"1\"" : std::string(" preserve=\"1\" userDrawn=\"1\"")) +
           "><p:cSld name=\"" + layout.name + "\">" + (cover ? background("tx2") : std::string{}) + kTreeHead + shapes +
           "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sldLayout>";
}

std::string first_slide_xml() {
    const auto holder = [](int id, const char* name, const char* attributes) {
        return "<p:sp><p:nvSpPr><p:cNvPr id=\"" + std::to_string(id) + "\" name=\"" + name +
               "\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph " + attributes +
               "/></p:nvPr></p:nvSpPr><p:spPr/><p:txBody><a:bodyPr/><a:lstStyle/><a:p><a:endParaRPr lang=\"zh-CN\"/></a:p></p:txBody></p:sp>";
    };
    return std::string(kXmlHead) + "<p:sld" + kNamespaces + "><p:cSld>" + kTreeHead + holder(2, "标题 1", "type=\"ctrTitle\"") +
           holder(3, "副标题 2", "type=\"subTitle\" idx=\"1\"") +
           "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sld>";
}

std::string relationships(const std::vector<std::pair<std::string, std::string>>& items) {
    std::string out = std::string(kXmlHead) + "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
    int id = 0;
    for (const auto& [type, target] : items) {
        out += "<Relationship Id=\"rId" + std::to_string(++id) + "\" Type=\"" + kRelations + type + "\" Target=\"" + target + "\"/>";
    }
    return out + "</Relationships>";
}

DeckTheme make_theme(const char* id, const char* name, bool dark, bool bold_cover, std::vector<const char*> colors) {
    DeckTheme out;
    out.id = id;
    out.name = name;
    out.dark = dark;
    out.bold_cover = bold_cover;
    out.dark1 = colors[0];
    out.light1 = colors[1];
    out.dark2 = colors[2];
    out.light2 = colors[3];
    for (int i = 0; i < 6; ++i) out.accents[i] = colors[static_cast<std::size_t>(4 + i)];
    out.link = colors[4];
    out.visited_link = colors[9];
    out.heading_latin = out.body_latin = "Arial";
    out.heading_east_asian = out.body_east_asian = "微软雅黑";
    return out;
}

} // namespace

const std::vector<DeckTheme>& deck_themes() {
    static const std::vector<DeckTheme> themes{
        make_theme("plain", "简洁", false, false,
            {"1F2937", "FFFFFF", "6B7280", "F3F4F6", "2563EB", "0D9488", "F59E0B", "DC2626", "7C3AED", "64748B"}),
        make_theme("business", "商务", false, true,
            {"1B2A41", "FFFFFF", "1E3A5F", "E8EDF3", "1F6FB2", "C08A2B", "4A8C7B", "B5533C", "6C5B7B", "7A8798"}),
        make_theme("dark", "深色", true, false,
            {"111827", "F9FAFB", "1F2937", "9CA3AF", "38BDF8", "34D399", "FBBF24", "F87171", "A78BFA", "94A3B8"}),
        make_theme("warm", "暖色", false, true,
            {"3B2A20", "FFFCF7", "7A3E1D", "F6E9DA", "D9622B", "E0A030", "6B8E4E", "B23A48", "8C5E58", "A08C7D"}),
        make_theme("forest", "森林", false, true,
            {"1D2B23", "FCFDFB", "1F4D36", "E6EEE7", "2F855A", "A3B18A", "D4A24C", "BC6C25", "40798C", "7D8F84"}),
        make_theme("mono", "黑白", false, false,
            {"111111", "FFFFFF", "555555", "F2F2F2", "E11D48", "111111", "737373", "A3A3A3", "404040", "D4D4D4"}),
    };
    return themes;
}

const DeckTheme* find_deck_theme(std::string_view id) {
    const auto& themes = deck_themes();
    const auto found = std::find_if(themes.begin(), themes.end(), [id](const DeckTheme& theme) { return theme.id == id; });
    return found == themes.end() ? nullptr : &*found;
}

std::string color_scheme_xml(const DeckTheme& theme, const std::string& prefix) {
    std::string out = "<" + prefix + "clrScheme name=\"" + theme.name + "\">" + color("dk1", theme.dark1, prefix) +
                      color("lt1", theme.light1, prefix) + color("dk2", theme.dark2, prefix) + color("lt2", theme.light2, prefix);
    const char* names[] = {"accent1", "accent2", "accent3", "accent4", "accent5", "accent6"};
    for (int i = 0; i < 6; ++i) out += color(names[i], theme.accents[i], prefix);
    return out + color("hlink", theme.link, prefix) + color("folHlink", theme.visited_link, prefix) + "</" + prefix + "clrScheme>";
}

std::string font_scheme_xml(const DeckTheme& theme, const std::string& prefix) {
    const auto group = [&prefix](const char* name, const std::string& latin, const std::string& east_asian) {
        return "<" + prefix + name + "><" + prefix + "latin typeface=\"" + latin + "\"/><" + prefix + "ea typeface=\"" + east_asian + "\"/><" +
               prefix + "cs typeface=\"\"/><" + prefix + "font script=\"Hans\" typeface=\"" + east_asian + "\"/></" + prefix + name + ">";
    };
    return "<" + prefix + "fontScheme name=\"" + theme.name + "\">" + group("majorFont", theme.heading_latin, theme.heading_east_asian) +
           group("minorFont", theme.body_latin, theme.body_east_asian) + "</" + prefix + "fontScheme>";
}

// 表格默认样式:表头用强调色,隔行浅底。写进文件里,不靠软件自带的定义。
std::string default_table_style_xml() {
    const auto text = [](const char* color, bool bold) {
        return "<a:tcTxStyle" + std::string(bold ? " b=\"on\"" : "") + "><a:fontRef idx=\"minor\"><a:prstClr val=\"black\"/></a:fontRef>"
               "<a:schemeClr val=\"" + color + "\"/></a:tcTxStyle>";
    };
    const auto edge = [](const char* side) {
        return "<a:" + std::string(side) + "><a:ln w=\"12700\" cmpd=\"sng\"><a:solidFill><a:schemeClr val=\"lt1\"/></a:solidFill></a:ln></a:" + side + ">";
    };
    const std::string borders = "<a:tcBdr>" + edge("left") + edge("right") + edge("top") + edge("bottom") + edge("insideH") + edge("insideV") + "</a:tcBdr>";
    const auto fill = [](const std::string& tint) {
        return "<a:fill><a:solidFill><a:schemeClr val=\"accent1\">" + tint + "</a:schemeClr></a:solidFill></a:fill>";
    };
    const std::string head = text("lt1", true) + "<a:tcStyle><a:tcBdr/>" + fill("") + "</a:tcStyle>";
    return "<a:tblStyle xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" styleId=\"" + std::string(kDefaultTableStyle) +
           "\" styleName=\"Medium Style 2 - Accent 1\">"
           "<a:wholeTbl>" + text("dk1", false) + "<a:tcStyle>" + borders + fill("<a:tint val=\"20000\"/>") + "</a:tcStyle></a:wholeTbl>"
           "<a:band1H><a:tcStyle><a:tcBdr/>" + fill("<a:tint val=\"40000\"/>") + "</a:tcStyle></a:band1H>"
           "<a:band2H><a:tcStyle><a:tcBdr/></a:tcStyle></a:band2H>"
           "<a:lastCol>" + head + "</a:lastCol><a:firstCol>" + head + "</a:firstCol><a:lastRow>" + head + "</a:lastRow><a:firstRow>" + head +
           "</a:firstRow></a:tblStyle>";
}

std::string table_styles_part() {
    return std::string(kXmlHead) + "<a:tblStyleLst xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" def=\"" +
           kDefaultTableStyle + "\">" + default_table_style_xml() + "</a:tblStyleLst>";
}

std::string new_deck(const DeckTheme& theme) {
    const auto layouts = make_layouts(theme);
    std::string types = std::string(kXmlHead) + "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>";
    const auto declare = [&types](const std::string& part, const char* kind) {
        types += "<Override PartName=\"/" + part + "\" ContentType=\"application/vnd.openxmlformats-officedocument." + kind + "+xml\"/>";
    };
    std::vector<std::pair<std::string, std::string>> parts;
    const auto add = [&parts, &declare](const std::string& part, const char* kind, std::string content) {
        declare(part, kind);
        parts.emplace_back(part, std::move(content));
    };
    add("ppt/presentation.xml", "presentationml.presentation.main",
        std::string(kXmlHead) + "<p:presentation" + kNamespaces + " saveSubsetFonts=\"1\"><p:sldMasterIdLst><p:sldMasterId id=\"2147483648\" r:id=\"rId1\"/>"
        "</p:sldMasterIdLst><p:sldIdLst><p:sldId id=\"256\" r:id=\"rId2\"/></p:sldIdLst><p:sldSz cx=\"12192000\" cy=\"6858000\"/>"
        "<p:notesSz cx=\"6858000\" cy=\"9144000\"/></p:presentation>");
    parts.emplace_back("ppt/_rels/presentation.xml.rels", relationships({{"slideMaster", "slideMasters/slideMaster1.xml"},
        {"slide", "slides/slide1.xml"}, {"theme", "theme/theme1.xml"}, {"tableStyles", "tableStyles.xml"}}));
    add("ppt/slides/slide1.xml", "presentationml.slide", first_slide_xml());
    parts.emplace_back("ppt/slides/_rels/slide1.xml.rels", relationships({{"slideLayout", "../slideLayouts/slideLayout1.xml"}}));
    add("ppt/slideMasters/slideMaster1.xml", "presentationml.slideMaster", master_xml(theme, layouts.size()));
    std::vector<std::pair<std::string, std::string>> master_links;
    for (std::size_t i = 0; i < layouts.size(); ++i) {
        const auto name = "slideLayout" + std::to_string(i + 1) + ".xml";
        master_links.emplace_back("slideLayout", "../slideLayouts/" + name);
        add("ppt/slideLayouts/" + name, "presentationml.slideLayout", layout_xml(theme, layouts[i]));
        parts.emplace_back("ppt/slideLayouts/_rels/" + name + ".rels", relationships({{"slideMaster", "../slideMasters/slideMaster1.xml"}}));
    }
    master_links.emplace_back("theme", "../theme/theme1.xml");
    parts.emplace_back("ppt/slideMasters/_rels/slideMaster1.xml.rels", relationships(master_links));
    add("ppt/theme/theme1.xml", "theme", theme_xml(theme));
    add("ppt/tableStyles.xml", "presentationml.tableStyles", table_styles_part());
    parts.emplace_back("_rels/.rels", relationships({{"officeDocument", "ppt/presentation.xml"}}));
    parts.insert(parts.begin(), {"[Content_Types].xml", types + "</Types>"});
    return make_package(parts);
}

} // namespace acecode::slides

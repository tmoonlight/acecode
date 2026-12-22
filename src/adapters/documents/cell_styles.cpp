#include "cell_styles.hpp"

#include "ooxml/xml_elements.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace acecode::documents {
namespace {

using namespace acecode::ooxml;

constexpr const char* kEmptyStyles =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
    "<fonts count=\"1\"><font><sz val=\"11\"/><name val=\"Calibri\"/><family val=\"2\"/></font></fonts>"
    "<fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill></fills>"
    "<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders>"
    "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
    "<cellXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/></cellXfs>"
    "<cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles></styleSheet>";

const std::vector<std::string_view> kSheetOrder{"numFmts", "fonts", "fills", "borders", "cellStyleXfs", "cellXfs", "cellStyles",
                                                "dxfs", "tableStyles", "colors", "extLst"};
const std::vector<std::string_view> kFontOrder{"b", "i", "strike", "condense", "extend", "outline", "shadow", "u", "vertAlign",
                                               "sz", "color", "name", "family", "charset", "scheme"};
const std::vector<std::string_view> kFormatOrder{"alignment", "protection", "extLst"};

// Excel 内置的数字格式,文件里只写编号。14 和 22 的样子随系统地区变,这里写英文的;货币和中文日期照中文版 Excel。
const std::map<int, std::string>& builtin_formats() {
    static const std::map<int, std::string> known{
        {0, "General"}, {1, "0"}, {2, "0.00"}, {3, "#,##0"}, {4, "#,##0.00"}, {5, "¥#,##0;¥-#,##0"},
        {6, "¥#,##0;[Red]¥-#,##0"}, {7, "¥#,##0.00;¥-#,##0.00"}, {8, "¥#,##0.00;[Red]¥-#,##0.00"}, {9, "0%"}, {10, "0.00%"}, {11, "0.00E+00"},
        {12, "# ?/?"}, {13, "# ?\?/??"}, {14, "m/d/yyyy"}, {15, "d-mmm-yy"}, {16, "d-mmm"}, {17, "mmm-yy"}, {18, "h:mm AM/PM"},
        {19, "h:mm:ss AM/PM"}, {20, "h:mm"}, {21, "h:mm:ss"}, {22, "m/d/yyyy h:mm"}, {27, "yyyy\"年\"m\"月\""}, {28, "m\"月\"d\"日\""},
        {29, "m\"月\"d\"日\""}, {30, "m/d/yy"}, {31, "yyyy\"年\"m\"月\"d\"日\""}, {32, "h\"时\"mm\"分\""}, {33, "h\"时\"mm\"分\"ss\"秒\""},
        {34, "上午/下午h\"时\"mm\"分\""}, {35, "上午/下午h\"时\"mm\"分\"ss\"秒\""}, {36, "yyyy\"年\"m\"月\""}, {37, "#,##0;-#,##0"}, {38, "#,##0;[Red]-#,##0"},
        {39, "#,##0.00;-#,##0.00"}, {40, "#,##0.00;[Red]-#,##0.00"}, {41, "_ * #,##0_ ;_ * -#,##0_ ;_ * \"-\"_ ;_ @_ "},
        {42, "_ ¥* #,##0_ ;_ ¥* -#,##0_ ;_ ¥* \"-\"_ ;_ @_ "}, {43, "_ * #,##0.00_ ;_ * -#,##0.00_ ;_ * \"-\"??_ ;_ @_ "},
        {44, "_ ¥* #,##0.00_ ;_ ¥* -#,##0.00_ ;_ ¥* \"-\"??_ ;_ @_ "}, {45, "mm:ss"}, {46, "[h]:mm:ss"}, {47, "mm:ss.0"}, {48, "##0.0E+0"},
        {49, "@"}, {50, "yyyy\"年\"m\"月\""}, {51, "m\"月\"d\"日\""}, {52, "yyyy\"年\"m\"月\""}, {53, "m\"月\"d\"日\""}, {54, "m\"月\"d\"日\""},
        {55, "上午/下午h\"时\"mm\"分\""}, {56, "上午/下午h\"时\"mm\"分\"ss\"秒\""}, {57, "yyyy\"年\"m\"月\""}, {58, "m\"月\"d\"日\""}};
    return known;
}

int number_of(const XmlNode& node, std::string_view name) { return std::atoi(node.value(name).c_str()); }

std::string flag(const std::optional<bool>& value) { return !value ? "-" : *value ? "1" : "0"; }

} // namespace

std::string CellFormat::key() const {
    const auto text = [](const std::optional<std::string>& value) { return value ? "=" + *value : std::string("-"); };
    return flag(bold) + flag(italic) + flag(underline) + flag(strike) + flag(wrap) + (size ? std::to_string(*size) : "-") + "\n" +
           text(color) + "\n" + text(fill) + "\n" + text(font) + "\n" + text(align) + "\n" + text(number_format);
}

StyleBook::StyleBook(std::string xml) : xml_(std::move(xml)) {
    if (xml_.empty()) xml_ = kEmptyStyles; // 只有真的加了格式才会写进文件
    index();
}

void StyleBook::index() {
    formats_.clear();
    const auto doc = XmlDocument::parse(xml_);
    if (!doc) return;
    std::map<int, std::string> codes = builtin_formats();
    for (const int item : doc->children(doc->child(doc->root(), "numFmts"), "numFmt")) {
        codes[number_of(doc->node(item), "numFmtId")] = doc->node(item).value("formatCode");
    }
    for (const int item : doc->children(doc->child(doc->root(), "cellXfs"), "xf")) {
        Format format;
        const auto code = codes.find(number_of(doc->node(item), "numFmtId"));
        format.code = code == codes.end() ? "General" : code->second;
        const int protection = doc->child(item, "protection");
        const auto locked = protection < 0 ? std::string{} : doc->node(protection).value("locked");
        format.locked = locked != "0" && locked != "false";
        formats_.push_back(std::move(format));
    }
}

const std::string& StyleBook::number_format(int style) const {
    static const std::string kGeneral = "General";
    return style >= 0 && style < count() ? formats_[static_cast<std::size_t>(style)].code : kGeneral;
}

bool StyleBook::locked(int style) const {
    return style < 0 || style >= count() || formats_[static_cast<std::size_t>(style)].locked;
}

// 往 <list> 末尾加一项,返回它的序号;已有相同的一项时直接用。没有这张表时按规定的位置建一张。
int StyleBook::append(std::string_view list, std::string_view item, const std::string& element) {
    const auto doc = XmlDocument::parse(xml_);
    const auto prefix = name_prefix(doc->node(0));
    const int table = doc->child(0, list);
    if (table < 0) {
        const auto name = prefix + std::string(list);
        const auto begin = doc->node(0).begin;
        xml_ = xml_.substr(0, begin) + with_child(xml_.substr(begin), kSheetOrder, {}, list, "<" + name + " count=\"1\">" + element + "</" + name + ">");
        changed_ = true;
        return 0;
    }
    const auto items = doc->children(table, item);
    // 从后往前找:刚加过的多半在后面。字体等表里前几项有特殊含义,相同也可以用。
    for (std::size_t i = items.size(); i > 0; --i) {
        if (node_xml(*doc, items[i - 1]) == element) return static_cast<int>(i) - 1;
    }
    const auto& node = doc->node(table);
    std::vector<XmlEdit> edits{set_attribute_edit(node, "count", std::to_string(items.size() + 1))};
    if (node.self_closing) {
        const auto name = std::string(node.name);
        edits = {{node.begin, node.end, "<" + name + " count=\"1\">" + element + "</" + name + ">"}};
    } else {
        edits.push_back({node.close_begin, node.close_begin, element});
    }
    xml_ = apply_xml_edits(xml_, std::move(edits)).value_or(xml_);
    changed_ = true;
    return static_cast<int>(items.size());
}

int StyleBook::number_format_id(const std::string& code) {
    for (const auto& [id, known] : builtin_formats()) {
        // 货币和 14 以后的日期格式样子随地区变,只有写法固定的才用内置编号。
        if (known == code && (id < 5 || (id > 8 && id < 14) || id == 20 || id == 21 || id == 45 || id == 46 || id == 49)) return id;
    }
    const auto doc = XmlDocument::parse(xml_);
    int next = 164;
    for (const int item : doc->children(doc->child(0, "numFmts"), "numFmt")) {
        const int id = number_of(doc->node(item), "numFmtId");
        if (doc->node(item).value("formatCode") == code) return id;
        next = std::max(next, id + 1);
    }
    const auto prefix = name_prefix(doc->node(0));
    append("numFmts", "numFmt", "<" + prefix + "numFmt numFmtId=\"" + std::to_string(next) + "\" formatCode=\"" + xml_escape_attribute(code) + "\"/>");
    return next;
}

std::optional<int> StyleBook::with_format(int style, const CellFormat& change) {
    if (change.empty()) return style;
    const auto known = made_.find({style, change.key()});
    if (known != made_.end()) return known->second;
    if (formats_.empty()) return std::nullopt;
    const int base = style >= 0 && style < count() ? style : 0;

    auto doc = XmlDocument::parse(xml_);
    const auto prefix = name_prefix(doc->node(0));
    const auto formats = doc->children(doc->child(0, "cellXfs"), "xf");
    auto format = node_xml(*doc, formats[static_cast<std::size_t>(base)]);
    const auto& node = doc->node(formats[static_cast<std::size_t>(base)]);
    if (change.changes_font()) {
        const auto fonts = doc->children(doc->child(0, "fonts"), "font");
        const auto index = static_cast<std::size_t>(std::max(0, number_of(node, "fontId")));
        auto font = index < fonts.size() ? node_xml(*doc, fonts[index]) : "<" + prefix + "font/>";
        const auto put = [&font, &prefix](std::string_view name, const std::string& attributes) {
            font = with_child(font, kFontOrder, {name}, name, "<" + prefix + std::string(name) + attributes + "/>");
        };
        const auto toggle = [&font, &put](std::string_view name, const std::optional<bool>& value) {
            if (!value) return;
            if (*value) put(name, "");
            else font = with_child(font, kFontOrder, {name}, name, "");
        };
        toggle("b", change.bold);
        toggle("i", change.italic);
        toggle("strike", change.strike);
        toggle("u", change.underline);
        if (change.size) put("sz", " val=\"" + std::to_string(std::lround(*change.size * 2) / 2) + (std::lround(*change.size * 2) % 2 ? ".5" : "") + "\"");
        if (change.color) put("color", " rgb=\"FF" + *change.color + "\"");
        if (change.font) {
            put("name", " val=\"" + xml_escape_attribute(*change.font) + "\"");
            // 留着 scheme 的话仍按主题字体显示。
            font = with_child(font, kFontOrder, {"scheme", "charset", "family"}, "family", "");
        }
        format = with_attribute(with_attribute(format, "fontId", std::to_string(append("fonts", "font", font))), "applyFont", "1");
    }
    if (change.fill) {
        int fill = 0;
        if (!change.fill->empty()) {
            fill = append("fills", "fill", "<" + prefix + "fill><" + prefix + "patternFill patternType=\"solid\"><" + prefix + "fgColor rgb=\"FF" +
                                               *change.fill + "\"/><" + prefix + "bgColor indexed=\"64\"/></" + prefix + "patternFill></" + prefix + "fill>");
        }
        format = with_attribute(with_attribute(format, "fillId", std::to_string(fill)), "applyFill", "1");
    }
    if (change.number_format) {
        format = with_attribute(with_attribute(format, "numFmtId", std::to_string(number_format_id(*change.number_format))), "applyNumberFormat", "1");
    }
    if (change.align || change.wrap) {
        const auto parsed = XmlDocument::parse(format);
        const int old = parsed->child(0, "alignment");
        auto alignment = old < 0 ? "<" + prefix + "alignment/>" : node_xml(*parsed, old);
        if (change.align) alignment = with_attribute(alignment, "horizontal", *change.align);
        if (change.wrap) alignment = with_attribute(alignment, "wrapText", *change.wrap ? "1" : "0");
        format = with_attribute(with_child(format, kFormatOrder, {"alignment"}, "alignment", alignment), "applyAlignment", "1");
    }
    const int out = append("cellXfs", "xf", format);
    index();
    made_[{style, change.key()}] = out;
    return out;
}

std::string number_format_problem(std::string& code) {
    if (code.empty() || code.size() > 250) return "a number format must have 1 to 250 characters";
    std::string out;
    int sections = 1;
    for (std::size_t at = 0; at < code.size(); ++at) {
        const char c = code[at];
        if (c == '"') {
            const auto close = code.find('"', at + 1);
            if (close == std::string::npos) return "a quote in the number format is not closed";
            out.append(code, at, close - at + 1);
            at = close;
        } else if (c == '\\' || c == '_' || c == '*') {
            if (at + 1 >= code.size()) return "the number format ends with a lone \"" + std::string(1, c) + "\"";
            out.append(code, at, 2);
            ++at;
        } else if (c == '[') {
            const auto close = code.find(']', at);
            if (close == std::string::npos) return "a bracket in the number format is not closed";
            out.append(code, at, close - at + 1);
            at = close;
        } else if (static_cast<unsigned char>(c) >= 0x80) {
            auto end = at;
            while (end < code.size() && static_cast<unsigned char>(code[end]) >= 0x80) ++end;
            out += "\"" + code.substr(at, end - at) + "\"";
            at = end - 1;
        } else if (code.compare(at, 7, "General") == 0) {
            out += "General";
            at += 6;
        } else if (code.compare(at, 5, "AM/PM") == 0) {
            out += "AM/PM";
            at += 4;
        } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
            const bool exponent = (c == 'E' || c == 'e') && at + 1 < code.size() && (code[at + 1] == '+' || code[at + 1] == '-');
            if (!exponent && std::string_view("yYmMdDhHsS").find(c) == std::string_view::npos) {
                return "put text in the number format inside double quotes (near \"" + code.substr(at, 10) + "\")";
            }
            out += c;
        } else {
            if (c == ';' && ++sections > 4) return "a number format has at most 4 sections";
            out += c;
        }
    }
    code = std::move(out);
    return {};
}

} // namespace acecode::documents

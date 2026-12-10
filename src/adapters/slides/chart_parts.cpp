#include "chart_parts.hpp"

#include "deck_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace acecode::slides {
namespace {

constexpr const char* kXmlHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
constexpr const char* kSheet = "Sheet1";

std::string number_text(double value) {
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.15g", value);
    return buffer;
}

// 0 → A,25 → Z,26 → AA。
std::string column_name(std::size_t index) {
    std::string out;
    for (++index; index > 0; index = (index - 1) / 26) out.insert(out.begin(), static_cast<char>('A' + (index - 1) % 26));
    return out;
}

std::string range(std::size_t column, std::size_t first_row, std::size_t last_row) {
    const auto name = "$" + column_name(column) + "$";
    return std::string(kSheet) + "!" + name + std::to_string(first_row) +
           (last_row > first_row ? ":" + name + std::to_string(last_row) : std::string{});
}

std::string point(const std::string& c, std::size_t index, const std::string& value) {
    return "<" + c + "pt idx=\"" + std::to_string(index) + "\"><" + c + "v>" + value + "</" + c + "v></" + c + "pt>";
}

std::string text_reference(const std::string& c, const std::string& formula, const std::vector<std::string>& values) {
    std::string points;
    for (std::size_t i = 0; i < values.size(); ++i) points += point(c, i, xml_escape_text(values[i]));
    return "<" + c + "strRef><" + c + "f>" + formula + "</" + c + "f><" + c + "strCache><" + c + "ptCount val=\"" +
           std::to_string(values.size()) + "\"/>" + points + "</" + c + "strCache></" + c + "strRef>";
}

std::string name_xml(const std::string& c, std::size_t series, const std::string& name) {
    return "<" + c + "tx>" + text_reference(c, range(series + 1, 1, 1), {name}) + "</" + c + "tx>";
}

std::string categories_xml(const std::string& c, const ChartData& data) {
    return "<" + c + "cat>" + text_reference(c, range(0, 2, data.categories.size() + 1), data.categories) + "</" + c + "cat>";
}

std::string values_xml(const std::string& c, std::size_t series, const ChartData& data, const std::string& format) {
    std::string points;
    const auto& values = data.series[series].values;
    for (std::size_t i = 0; i < values.size(); ++i) if (values[i]) points += point(c, i, number_text(*values[i]));
    return "<" + c + "val><" + c + "numRef><" + c + "f>" + range(series + 1, 2, data.categories.size() + 1) + "</" + c + "f><" + c +
           "numCache><" + c + "formatCode>" + xml_escape_text(format) + "</" + c + "formatCode><" + c + "ptCount val=\"" +
           std::to_string(data.categories.size()) + "\"/>" + points + "</" + c + "numCache></" + c + "numRef></" + c + "val>";
}

std::string accent(std::size_t index) { return "<a:solidFill><a:schemeClr val=\"accent" + std::to_string(index % 6 + 1) + "\"/></a:solidFill>"; }

std::string axis_text(int size) {
    return "<c:txPr><a:bodyPr/><a:lstStyle/><a:p><a:pPr><a:defRPr sz=\"" + std::to_string(size * 100) +
           "\"><a:solidFill><a:schemeClr val=\"tx1\"/></a:solidFill></a:defRPr></a:pPr><a:endParaRPr lang=\"zh-CN\"/></a:p></c:txPr>";
}

std::string axes(const std::string& kind) {
    const bool horizontal = kind == "bar";
    const std::string line = "<c:spPr><a:ln w=\"9525\"><a:solidFill><a:schemeClr val=\"tx1\"><a:alpha val=\"25000\"/></a:schemeClr></a:solidFill></a:ln></c:spPr>";
    // 条形图从上往下排,与表格里的顺序一致。
    return "<c:catAx><c:axId val=\"111111111\"/><c:scaling><c:orientation val=\"" + std::string(horizontal ? "maxMin" : "minMax") +
           "\"/></c:scaling><c:delete val=\"0\"/><c:axPos val=\"" + (horizontal ? "l" : "b") +
           "\"/><c:numFmt formatCode=\"General\" sourceLinked=\"1\"/><c:majorTickMark val=\"none\"/><c:minorTickMark val=\"none\"/>"
           "<c:tickLblPos val=\"low\"/>" + line + axis_text(14) +
           "<c:crossAx val=\"222222222\"/><c:crosses val=\"autoZero\"/><c:auto val=\"1\"/><c:lblAlgn val=\"ctr\"/><c:lblOffset val=\"100\"/>"
           "<c:noMultiLvlLbl val=\"0\"/></c:catAx><c:valAx><c:axId val=\"222222222\"/><c:scaling><c:orientation val=\"minMax\"/></c:scaling>"
           "<c:delete val=\"0\"/><c:axPos val=\"" + (horizontal ? "t" : "l") + "\"/><c:majorGridlines>" + line +
           "</c:majorGridlines><c:numFmt formatCode=\"General\" sourceLinked=\"1\"/><c:majorTickMark val=\"none\"/><c:minorTickMark val=\"none\"/>"
           "<c:tickLblPos val=\"nextTo\"/><c:spPr><a:ln><a:noFill/></a:ln></c:spPr>" + axis_text(14) +
           "<c:crossAx val=\"111111111\"/><c:crosses val=\"" + (horizontal ? "max" : "autoZero") + "\"/><c:crossBetween val=\"" +
           (kind == "area" ? "midCat" : "between") + "\"/></c:valAx>";
}

std::string series_xml(const std::string& kind, const ChartData& data, std::size_t index) {
    const auto n = std::to_string(index);
    const bool round = kind == "pie" || kind == "doughnut";
    std::string out = "<c:ser><c:idx val=\"" + n + "\"/><c:order val=\"" + n + "\"/>" + name_xml("c:", index, data.series[index].name);
    if (kind == "line") {
        out += "<c:spPr><a:ln w=\"34925\" cap=\"rnd\">" + accent(index) + "<a:round/></a:ln></c:spPr><c:marker><c:symbol val=\"circle\"/><c:size val=\"7\"/>"
               "<c:spPr>" + accent(index) + "<a:ln><a:noFill/></a:ln></c:spPr></c:marker>";
    } else if (!round) {
        out += "<c:spPr>" + accent(index) + "</c:spPr>" + (kind == "area" ? "" : "<c:invertIfNegative val=\"0\"/>");
    } else {
        for (std::size_t i = 0; i < data.categories.size(); ++i) {
            out += "<c:dPt><c:idx val=\"" + std::to_string(i) + "\"/><c:bubble3D val=\"0\"/><c:spPr>" + accent(i) +
                   "<a:ln w=\"19050\"><a:solidFill><a:schemeClr val=\"bg1\"/></a:solidFill></a:ln></c:spPr></c:dPt>";
        }
        out += "<c:dLbls><c:spPr><a:noFill/><a:ln><a:noFill/></a:ln></c:spPr><c:txPr><a:bodyPr/><a:lstStyle/><a:p><a:pPr><a:defRPr sz=\"1400\" b=\"1\">"
               "<a:solidFill><a:srgbClr val=\"FFFFFF\"/></a:solidFill></a:defRPr></a:pPr><a:endParaRPr lang=\"zh-CN\"/></a:p></c:txPr>"
               "<c:showLegendKey val=\"0\"/><c:showVal val=\"0\"/><c:showCatName val=\"0\"/><c:showSerName val=\"0\"/><c:showPercent val=\"1\"/>"
               "<c:showBubbleSize val=\"0\"/><c:showLeaderLines val=\"0\"/></c:dLbls>";
    }
    out += categories_xml("c:", data) + values_xml("c:", index, data, "General");
    return out + (kind == "line" ? "<c:smooth val=\"0\"/>" : "") + "</c:ser>";
}

std::string cached_format(const XmlDocument& doc, int series) {
    const int values = doc.child(series, "val");
    const int format = values < 0 ? -1 : doc.descendant(values, "formatCode");
    return format < 0 ? "General" : doc.text_of(format);
}

// 分类轴或数值轴上的一列缓存:有的点可能缺。
std::vector<std::optional<std::string>> cached(const XmlDocument& doc, int holder, std::string& error) {
    std::vector<std::optional<std::string>> out;
    if (holder < 0) return out;
    if (doc.descendant(holder, "multiLvlStrRef") >= 0) {
        error = "the chart has several levels of categories";
        return out;
    }
    const int count = doc.descendant(holder, "ptCount");
    if (count >= 0) out.resize(static_cast<std::size_t>(std::clamp(std::atoi(doc.node(count).value("val").c_str()), 0, 100000)));
    for (const int item : doc.descendants(holder, "pt")) {
        const auto index = static_cast<std::size_t>(std::max(0, std::atoi(doc.node(item).value("idx").c_str())));
        const int value = doc.child(item, "v");
        if (index < out.size() && value >= 0) out[index] = doc.text_of(value);
    }
    return out;
}

struct SeriesNodes {
    int plot_area = -1;
    std::vector<int> series; // 按出现顺序
    int groups = 0;          // 有系列的图表组,组合图大于 1
};

std::optional<SeriesNodes> find_series(const XmlDocument& doc, std::string& error) {
    SeriesNodes out;
    const int chart = doc.child(doc.root(), "chart");
    out.plot_area = chart < 0 ? -1 : doc.child(chart, "plotArea");
    if (out.plot_area < 0) {
        error = "the chart cannot be read";
        return std::nullopt;
    }
    for (const int group : doc.node(out.plot_area).children) {
        const auto local = doc.node(group).local;
        const auto members = doc.children(group, "ser");
        if (members.empty()) continue;
        if (local == "scatterChart" || local == "bubbleChart" || local == "stockChart" || local == "surfaceChart" || local == "surface3DChart") {
            error = "scatter, bubble, stock and surface charts cannot be changed here";
            return std::nullopt;
        }
        ++out.groups;
        out.series.insert(out.series.end(), members.begin(), members.end());
    }
    if (out.series.empty()) {
        error = "the chart has no series";
        return std::nullopt;
    }
    return out;
}

// 照 model 做第 index 个系列:换编号和颜色,去掉单个点的格式和扩展。
std::string fresh_series(const std::string& model, std::size_t index) {
    const auto doc = XmlDocument::parse(model);
    if (!doc) return model;
    std::vector<XmlEdit> edits;
    for (const auto name : {"idx", "order"}) {
        const int node = doc->child(doc->root(), name);
        if (node >= 0) edits.push_back(set_attribute_edit(doc->node(node), "val", std::to_string(index)));
    }
    for (const auto name : {"dPt", "extLst", "trendline", "errBars"}) {
        for (const int node : doc->children(doc->root(), name)) edits.push_back(remove_node_edit(doc->node(node)));
    }
    for (const int color : doc->descendants(doc->root(), "schemeClr")) {
        if (doc->node(color).value("val").rfind("accent", 0) == 0) {
            edits.push_back(set_attribute_edit(doc->node(color), "val", "accent" + std::to_string(index % 6 + 1)));
        }
    }
    return apply_xml_edits(model, std::move(edits)).value_or(model);
}

const std::vector<std::string_view> kSeriesOrder{
    "idx", "order", "tx", "spPr", "invertIfNegative", "pictureOptions", "marker", "explosion", "dPt", "dLbls", "trendline", "errBars",
    "cat", "val", "smooth", "shape", "extLst"};

} // namespace

bool is_chart_kind(const std::string& kind) {
    return kind == "column" || kind == "bar" || kind == "line" || kind == "pie" || kind == "doughnut" || kind == "area";
}

std::string new_chart_xml(const std::string& kind, bool stacked, const std::string& title, const ChartData& data) {
    const bool round = kind == "pie" || kind == "doughnut";
    std::string series;
    for (std::size_t i = 0; i < data.series.size(); ++i) series += series_xml(kind, data, i);
    const std::string ids = "<c:axId val=\"111111111\"/><c:axId val=\"222222222\"/>";
    const std::string grouping = "<c:grouping val=\"" + std::string(stacked ? "stacked" : kind == "line" || kind == "area" ? "standard" : "clustered") + "\"/>";
    std::string plot;
    if (kind == "column" || kind == "bar") {
        plot = "<c:barChart><c:barDir val=\"" + std::string(kind == "bar" ? "bar" : "col") + "\"/>" + grouping + "<c:varyColors val=\"0\"/>" + series +
               "<c:gapWidth val=\"80\"/><c:overlap val=\"" + (stacked ? "100" : "-10") + "\"/>" + ids + "</c:barChart>";
    } else if (kind == "line") {
        plot = "<c:lineChart>" + grouping + "<c:varyColors val=\"0\"/>" + series + "<c:marker val=\"1\"/>" + ids + "</c:lineChart>";
    } else if (kind == "area") {
        plot = "<c:areaChart>" + grouping + "<c:varyColors val=\"0\"/>" + series + ids + "</c:areaChart>";
    } else {
        const std::string name = kind == "pie" ? "c:pieChart" : "c:doughnutChart";
        plot = "<" + name + "><c:varyColors val=\"1\"/>" + series + "<c:firstSliceAng val=\"0\"/>" +
               (kind == "pie" ? "" : "<c:holeSize val=\"60\"/>") + "</" + name + ">";
    }
    const std::string heading = title.empty() ? "<c:autoTitleDeleted val=\"1\"/>"
        : "<c:title><c:tx><c:rich><a:bodyPr/><a:lstStyle/><a:p><a:pPr><a:defRPr sz=\"1800\" b=\"1\"/></a:pPr><a:r><a:rPr lang=\"zh-CN\" sz=\"1800\" b=\"1\">"
          "<a:solidFill><a:schemeClr val=\"tx1\"/></a:solidFill></a:rPr><a:t>" + xml_escape_text(title) +
          "</a:t></a:r></a:p></c:rich></c:tx><c:overlay val=\"0\"/></c:title><c:autoTitleDeleted val=\"0\"/>";
    const std::string legend = round || data.series.size() > 1
        ? "<c:legend><c:legendPos val=\"" + std::string(round ? "r" : "b") + "\"/><c:overlay val=\"0\"/>" + axis_text(14) + "</c:legend>" : std::string{};
    return std::string(kXmlHead) + "<c:chartSpace xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" "
           "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
           "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"><c:date1904 val=\"0\"/><c:roundedCorners val=\"0\"/><c:chart>" +
           heading + "<c:plotArea><c:layout/>" + plot + (round ? std::string{} : axes(kind)) + "</c:plotArea>" + legend +
           "<c:plotVisOnly val=\"1\"/><c:dispBlanksAs val=\"gap\"/></c:chart><c:spPr><a:noFill/><a:ln><a:noFill/></a:ln></c:spPr>"
           "<c:txPr><a:bodyPr/><a:lstStyle/><a:p><a:pPr><a:defRPr/></a:pPr><a:endParaRPr lang=\"zh-CN\"/></a:p></c:txPr>"
           "<c:externalData r:id=\"rId1\"><c:autoUpdate val=\"0\"/></c:externalData></c:chartSpace>";
}

std::string chart_workbook(const ChartData& data) {
    const auto text_cell = [](const std::string& place, const std::string& text) {
        return text.empty() ? std::string{}
            : "<c r=\"" + place + "\" t=\"inlineStr\"><is><t xml:space=\"preserve\">" + xml_escape_text(text) + "</t></is></c>";
    };
    std::string rows = "<row r=\"1\">";
    for (std::size_t s = 0; s < data.series.size(); ++s) rows += text_cell(column_name(s + 1) + "1", data.series[s].name);
    rows += "</row>";
    for (std::size_t i = 0; i < data.categories.size(); ++i) {
        const auto row = std::to_string(i + 2);
        rows += "<row r=\"" + row + "\">" + text_cell("A" + row, data.categories[i]);
        for (std::size_t s = 0; s < data.series.size(); ++s) {
            const auto& values = data.series[s].values;
            if (i < values.size() && values[i]) rows += "<c r=\"" + column_name(s + 1) + row + "\"><v>" + number_text(*values[i]) + "</v></c>";
        }
        rows += "</row>";
    }
    const std::string main = "xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"";
    const std::string relations = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    const std::string type = "application/vnd.openxmlformats-officedocument.spreadsheetml.";
    return make_package({
        {"[Content_Types].xml", std::string(kXmlHead) + "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
            "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/>"
            "<Override PartName=\"/xl/workbook.xml\" ContentType=\"" + type + "sheet.main+xml\"/>"
            "<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"" + type + "worksheet+xml\"/>"
            "<Override PartName=\"/xl/styles.xml\" ContentType=\"" + type + "styles+xml\"/></Types>"},
        {"_rels/.rels", std::string(kXmlHead) + "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" Type=\"" + relations + "/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>"},
        {"xl/workbook.xml", std::string(kXmlHead) + "<workbook " + main + " xmlns:r=\"" + relations + "\"><sheets><sheet name=\"" + kSheet +
            "\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>"},
        {"xl/_rels/workbook.xml.rels", std::string(kXmlHead) + "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" Type=\"" + relations + "/worksheet\" Target=\"worksheets/sheet1.xml\"/>"
            "<Relationship Id=\"rId2\" Type=\"" + relations + "/styles\" Target=\"styles.xml\"/></Relationships>"},
        {"xl/worksheets/sheet1.xml", std::string(kXmlHead) + "<worksheet " + main + "><sheetData>" + rows + "</sheetData></worksheet>"},
        {"xl/styles.xml", std::string(kXmlHead) + "<styleSheet " + main + "><fonts count=\"1\"><font><sz val=\"11\"/><name val=\"Arial\"/></font></fonts>"
            "<fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill></fills>"
            "<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders><cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
            "<cellXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/></cellXfs></styleSheet>"},
    });
}

std::optional<ChartData> read_chart_data(const std::string& chart_xml, std::string& error) {
    const auto doc = XmlDocument::parse(chart_xml);
    if (!doc) {
        error = "the chart cannot be read";
        return std::nullopt;
    }
    const auto nodes = find_series(*doc, error);
    if (!nodes) return std::nullopt;
    ChartData out;
    for (const int series : nodes->series) {
        const auto names = cached(*doc, doc->child(series, "cat"), error);
        const auto values = cached(*doc, doc->child(series, "val"), error);
        if (!error.empty()) return std::nullopt;
        if (names.size() > out.categories.size()) {
            const auto known = out.categories.size();
            out.categories.resize(names.size());
            for (std::size_t i = known; i < names.size(); ++i) out.categories[i] = names[i].value_or(std::string{});
        }
        ChartSeries item;
        const auto title = cached(*doc, doc->child(series, "tx"), error);
        if (!title.empty()) item.name = title.front().value_or(std::string{});
        for (const auto& value : values) {
            if (value) item.values.emplace_back(std::strtod(value->c_str(), nullptr));
            else item.values.emplace_back();
        }
        if (values.size() > out.categories.size()) out.categories.resize(values.size());
        out.series.push_back(std::move(item));
    }
    for (auto& item : out.series) item.values.resize(out.categories.size());
    return out;
}

std::optional<std::string> chart_with_data(const std::string& chart_xml, const ChartData& data, std::string& error) {
    const auto doc = XmlDocument::parse(chart_xml);
    if (!doc) {
        error = "the chart cannot be read";
        return std::nullopt;
    }
    const auto nodes = find_series(*doc, error);
    if (!nodes) return std::nullopt;
    for (const int series : nodes->series) if (doc->descendant(series, "multiLvlStrRef") >= 0) {
        error = "the chart has several levels of categories";
        return std::nullopt;
    }
    if (nodes->groups > 1 && nodes->series.size() != data.series.size()) {
        error = "this chart combines several types; the number of series must stay " + std::to_string(nodes->series.size());
        return std::nullopt;
    }
    std::vector<XmlEdit> edits;
    const auto prefix = name_prefix(doc->node(nodes->series.front()));
    const auto filled = [&data, &prefix](std::string xml, std::size_t index, const std::string& format) {
        xml = with_child(xml, kSeriesOrder, {"tx"}, "tx", name_xml(prefix, index, data.series[index].name));
        xml = with_child(xml, kSeriesOrder, {"cat"}, "cat", categories_xml(prefix, data));
        xml = with_child(xml, kSeriesOrder, {"val"}, "val", values_xml(prefix, index, data, format));
        // 单独改过格式的点,超出新的点数就去掉。
        const auto series = XmlDocument::parse(xml);
        std::vector<XmlEdit> dead;
        for (const int item : series ? series->children(series->root(), "dPt") : std::vector<int>{}) {
            const int number = series->child(item, "idx");
            if (number >= 0 && std::atoi(series->node(number).value("val").c_str()) >= static_cast<int>(data.categories.size())) {
                dead.push_back(remove_node_edit(series->node(item)));
            }
        }
        return apply_xml_edits(xml, std::move(dead)).value_or(xml);
    };
    std::string extra;
    for (std::size_t i = 0; i < std::max(nodes->series.size(), data.series.size()); ++i) {
        if (i >= data.series.size()) {
            edits.push_back(remove_node_edit(doc->node(nodes->series[i])));
        } else if (i < nodes->series.size()) {
            const auto& node = doc->node(nodes->series[i]);
            edits.push_back({node.begin, node.end, filled(node_xml(*doc, nodes->series[i]), i, cached_format(*doc, nodes->series[i]))});
        } else {
            extra += filled(fresh_series(node_xml(*doc, nodes->series.back()), i), i, cached_format(*doc, nodes->series.back()));
        }
    }
    if (!extra.empty()) edits.back().replacement += extra; // 紧跟在最后一个系列后面
    auto out = apply_xml_edits(chart_xml, std::move(edits));
    if (!out) {
        error = "the chart cannot be changed";
        return std::nullopt;
    }
    return declare_prefixes(std::move(*out));
}

bool is_plain_workbook(const std::string& bytes) {
    const auto package = PptxPackage::open_archive(bytes);
    if (!package) return false;
    int sheets = 0;
    for (const auto& part : package->parts()) {
        if (part.rfind("xl/worksheets/", 0) == 0 && part.find("/_rels/") == std::string::npos) {
            ++sheets;
            const auto raw = package->read(part);
            if (!raw || raw->find("<f>") != std::string::npos || raw->find("<f ") != std::string::npos) return false;
        }
        for (const auto kind : {"vbaProject", "xl/drawings/", "xl/charts/", "xl/pivot", "xl/externalLinks/", "xl/comments"}) {
            if (part.find(kind) != std::string::npos) return false;
        }
    }
    return sheets == 1;
}

} // namespace acecode::slides

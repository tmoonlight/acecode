// 图表:插入、改数据。图表部件和内嵌工作簿怎么写在 chart_parts.cpp。
#include "edit_common.hpp"

#include "chart_parts.hpp"
#include "ooxml/package_parts.hpp"

namespace acecode::slides::edit {
namespace {

constexpr const char* kRelations = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/";
constexpr const char* kWorkbookType = "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet";
constexpr std::size_t kMaxSeries = 50;
constexpr std::size_t kMaxCategories = 500;

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

ChartData data_param(const json& edit) {
    ChartData out;
    out.categories = texts_param(edit, "categories");
    if (out.categories.empty() || out.categories.size() > kMaxCategories) fail("categories must list 1 to 500 labels");
    if (!present(edit, "series") || !edit["series"].is_array() || edit["series"].empty() || edit["series"].size() > kMaxSeries) {
        fail("series must list 1 to 50 items like {\"name\":\"Sales\",\"values\":[1,2,3]}");
    }
    for (const auto& item : edit["series"]) {
        if (!item.is_object() || !present(item, "values") || !item["values"].is_array()) fail("each series needs a name and values");
        ChartSeries series;
        series.name = optional_text(item, "name");
        for (const auto& value : item["values"]) {
            if (value.is_number()) series.values.emplace_back(value.get<double>());
            else if (value.is_null()) series.values.emplace_back();
            else fail("values must be numbers; use null for a gap");
        }
        if (series.values.size() != out.categories.size()) {
            fail("series \"" + series.name + "\" has " + std::to_string(series.values.size()) + " values for " +
                 std::to_string(out.categories.size()) + " categories");
        }
        out.series.push_back(std::move(series));
    }
    return out;
}

std::string store_workbook(PptxPackage& package, const ChartData& data) {
    const auto part = next_part_name(package, "ppt/embeddings/Microsoft_Excel_Sheet1.xlsx");
    package.write(part, chart_workbook(data));
    add_extension_type(package, "xlsx", kWorkbookType);
    return part;
}

std::string chart_part_of(const PptxPackage& package, const Target& target) {
    const auto& doc = target.slide.doc;
    for (const int node : doc.descendants(target.shape->node, "chart")) {
        for (const auto& attribute : doc.node(node).attributes) {
            if (!ends_with(attribute.name, ":id")) continue;
            for (const auto& link : package.relationships(target.slide.part)) {
                if (link.id == xml_unescape(attribute.raw_value) && !link.external && ends_with(link.type, "/chart")) return link.target;
            }
        }
    }
    fail(target.where + " is a chart type that cannot be changed here");
}

} // namespace

Done add_chart(PptxPackage& package, const json& edit, DeckEditResult& result) {
    require_transitional(package);
    const auto index = slide_param(edit, package);
    const auto kind = text_param(edit, "chart");
    if (!is_chart_kind(kind)) fail("chart must be column, bar, line, pie, doughnut or area");
    const auto data = data_param(edit);
    if ((kind == "pie" || kind == "doughnut") && data.series.size() > 1) fail("a " + kind + " chart shows one series");
    const auto rect = rect_param(edit);
    const auto part = next_part_name(package, "ppt/charts/chart1.xml");
    package.write(part, new_chart_xml(kind, flag_param(edit, "stacked").value_or(false), optional_text(edit, "title"), data));
    add_content_type(package, part, "application/vnd.openxmlformats-officedocument.drawingml.chart+xml");
    add_relationship(package, part, std::string(kRelations) + "package", store_workbook(package, data)); // 第一条关系就是 rId1
    const auto link = add_relationship(package, package.slides()[index], std::string(kRelations) + "chart", part);
    const auto slide = open_slide(package, index);
    const int id = next_shape_id(slide);
    result.created = {id};
    auto frame = transform_xml("a:", rect);
    frame.replace(frame.find("<a:xfrm>"), 8, "<p:xfrm>");
    frame.replace(frame.find("</a:xfrm>"), 9, "</p:xfrm>");
    append_shape(package, slide, "<p:graphicFrame><p:nvGraphicFramePr><p:cNvPr id=\"" + std::to_string(id) + "\" name=\"Chart " +
        std::to_string(id - 1) + "\"/><p:cNvGraphicFramePr/><p:nvPr/></p:nvGraphicFramePr>" + frame +
        "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/chart\">"
        "<c:chart xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" r:id=\"" + link +
        "\"/></a:graphicData></a:graphic></p:graphicFrame>");
    return "slide " + std::to_string(index + 1) + ": added chart, shape " + std::to_string(id);
}

Done set_chart_data(PptxPackage& package, const json& edit) {
    const auto target = find_target(edit, package);
    require_plain(target);
    if (target.shape->kind != "chart") fail(target.where + " is not a chart");
    const auto part = chart_part_of(package, target);
    const auto raw = package.read(part);
    if (!raw) fail(target.where + " cannot be read");
    const auto data = data_param(edit);
    std::string error;
    auto next = chart_with_data(*raw, data, error);
    if (!next) fail(target.where + ": " + error);
    std::string workbook;
    for (const auto& link : package.relationships(part)) {
        if (ends_with(link.type, "/oleObject") || (link.external && ends_with(link.type, "/package"))) {
            fail(target.where + " is linked to another file; change the data there");
        }
        if (!link.external && ends_with(link.type, "/package") && package.has(link.target)) workbook = link.target;
    }
    if (!workbook.empty()) {
        // 里面还有公式或别的表时,整份换掉会丢东西。
        const auto bytes = package.read(workbook);
        if (!bytes || !is_plain_workbook(*bytes)) fail(target.where + " has a data sheet with formulas or several sheets; change it in PowerPoint");
        package.write(workbook, chart_workbook(data));
    } else {
        const auto id = add_relationship(package, part, std::string(kRelations) + "package", store_workbook(package, data));
        const auto doc = XmlDocument::parse(*next);
        if (!doc) fail(target.where + " cannot be changed");
        const auto prefix = name_prefix(doc->node(doc->root()));
        const auto element = "<" + prefix + "externalData xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" r:id=\"" + id +
                             "\"><" + prefix + "autoUpdate val=\"0\"/></" + prefix + "externalData>";
        static const std::vector<std::string_view> order{"date1904", "lang", "roundedCorners", "AlternateContent", "style", "clrMapOvr", "pivotFmts",
            "protection", "chart", "spPr", "txPr", "externalData", "printSettings", "userShapes", "extLst"};
        const auto& root = doc->node(doc->root());
        const auto whole = node_xml(*doc, doc->root());
        *next = next->substr(0, root.begin) + with_child(whole, order, {"externalData"}, "externalData", element);
    }
    package.write(part, std::move(*next));
    return target.where + ": chart data set";
}

} // namespace acecode::slides::edit

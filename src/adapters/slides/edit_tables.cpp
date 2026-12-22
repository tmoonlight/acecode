// 表格:插入、增删行列。
#include "edit_common.hpp"

#include "deck_template.hpp"
#include "ooxml/package_parts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace acecode::slides::edit {
namespace {

constexpr double kRowHeight = 40;
constexpr std::size_t kMaxRows = 75;
constexpr std::size_t kMaxColumns = 75;

double number(const XmlNode& node, const char* name) { return std::strtod(node.value(name).c_str(), nullptr); }

// part 是表格所在页面的 XML,用来定中日韩文字的语言标记。
std::string cell_xml(const std::string& text, std::string_view part) {
    std::string paragraphs;
    std::size_t at = 0;
    while (true) {
        const auto stop = std::min(text.find('\n', at), text.size());
        const auto line = text.substr(at, stop - at);
        const auto language = east_asian_language(part, line);
        const auto properties = language.empty() ? std::string("<a:rPr/>")
            : "<a:rPr lang=\"" + language + "\" altLang=\"en-US\"/>";
        paragraphs += line.empty() ? std::string("<a:p><a:endParaRPr/></a:p>")
            : "<a:p><a:r>" + properties + "<a:t>" + xml_escape_text(line) + "</a:t></a:r></a:p>";
        if (stop == text.size()) break;
        at = stop + 1;
    }
    return "<a:tc><a:txBody><a:bodyPr/><a:lstStyle/>" + paragraphs + "</a:txBody><a:tcPr anchor=\"ctr\"/></a:tc>";
}

// 文件里没有这个样式的定义时补上,别的软件和编辑器才画得出来。
void ensure_table_style(PptxPackage& package) {
    const auto main = package.presentation_part();
    const auto part = related_part(package, main, "/tableStyles");
    if (part.empty()) {
        const std::string name = "ppt/tableStyles.xml";
        package.write(name, table_styles_part());
        add_content_type(package, name, "application/vnd.openxmlformats-officedocument.presentationml.tableStyles+xml");
        add_relationship(package, main, "http://schemas.openxmlformats.org/officeDocument/2006/relationships/tableStyles", name);
        return;
    }
    const auto raw = package.read(part);
    const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
    if (!doc || raw->find(kDefaultTableStyle, raw->find("styleId=")) != std::string::npos) return;
    const auto& root = doc->node(doc->root());
    if (root.self_closing) {
        package.write(part, table_styles_part());
    } else if (auto next = apply_xml_edits(*raw, {{root.close_begin, root.close_begin, default_table_style_xml()}})) {
        package.write(part, std::move(*next));
    }
}

// 有合并单元格时,增删一行一列要连着改合并范围,容易改坏,不做。
void require_unmerged(const Target& target) {
    const auto& doc = target.slide.doc;
    for (const int cell : doc.descendants(target.shape->table, "tc")) {
        for (const auto name : {"gridSpan", "rowSpan", "hMerge", "vMerge"}) {
            if (doc.node(cell).attribute(name)) fail(target.where + " has merged cells; rows and columns cannot be changed here");
        }
    }
}

// 照着一格做一格新的:格式相同,换成给定的文字。
std::string cell_like(const XmlDocument& doc, int cell, const std::string& text) {
    const int body = doc.child(cell, "txBody");
    if (body < 0) return node_xml(doc, cell);
    const auto next = body_with_text(doc, body, text, nullptr);
    const auto& outer = doc.node(cell);
    const auto& inner = doc.node(body);
    return doc.text().substr(outer.begin, inner.begin - outer.begin) + next.value_or(node_xml(doc, body)) +
           doc.text().substr(inner.end, outer.end - inner.end);
}

// 行和列在扩展里各有一个不重复的编号。
std::string with_fresh_mark(std::string xml, const XmlDocument& table, const char* local) {
    double largest = 10000;
    for (const int node : table.descendants(0, local)) largest = std::max(largest, number(table.node(node), "val"));
    const auto doc = XmlDocument::parse(xml);
    const int mark = doc ? doc->descendant(doc->root(), local) : -1;
    if (mark < 0) return xml;
    return apply_xml_edits(xml, {set_attribute_edit(doc->node(mark), "val", whole_text(largest + 1))}).value_or(xml);
}

} // namespace

Done add_table(PptxPackage& package, const json& edit, DeckEditResult& result) {
    require_transitional(package);
    const auto index = slide_param(edit, package);
    if (!present(edit, "rows") || !edit["rows"].is_array() || edit["rows"].empty()) fail("rows must be a non-empty list of rows");
    std::vector<std::vector<std::string>> rows;
    std::size_t columns = 0;
    for (const auto& row : edit["rows"]) {
        rows.push_back(texts_param(json{{"row", row}}, "row"));
        columns = std::max(columns, rows.back().size());
    }
    if (!columns || columns > kMaxColumns || rows.size() > kMaxRows) fail("a table has 1 to 75 rows and columns");
    const double width = emu(number_param(edit, "width"));
    const double height = emu(number_or(edit, "height", kRowHeight * static_cast<double>(rows.size())));
    if (width <= 0 || height <= 0) fail("width and height must be greater than 0");
    const ShapeRect rect{emu(number_param(edit, "x")), emu(number_param(edit, "y")), width, height};
    ensure_table_style(package);
    std::string grid;
    for (std::size_t i = 0; i < columns; ++i) grid += "<a:gridCol w=\"" + whole_text(width / static_cast<double>(columns)) + "\"/>";
    const auto slide = open_slide(package, index);
    std::string body;
    for (auto& row : rows) {
        row.resize(columns);
        body += "<a:tr h=\"" + whole_text(height / static_cast<double>(rows.size())) + "\">";
        for (const auto& text : row) body += cell_xml(text, slide.doc.text());
        body += "</a:tr>";
    }
    const int id = next_shape_id(slide);
    result.created = {id};
    auto frame = transform_xml("a:", rect);
    frame.replace(frame.find("<a:xfrm>"), 8, "<p:xfrm>");
    frame.replace(frame.find("</a:xfrm>"), 9, "</p:xfrm>");
    append_shape(package, slide, "<p:graphicFrame><p:nvGraphicFramePr><p:cNvPr id=\"" + std::to_string(id) + "\" name=\"Table " +
        std::to_string(id - 1) + "\"/><p:cNvGraphicFramePr><a:graphicFrameLocks noGrp=\"1\"/></p:cNvGraphicFramePr><p:nvPr/></p:nvGraphicFramePr>" +
        frame + "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/table\"><a:tbl><a:tblPr firstRow=\"1\" bandRow=\"1\">"
        "<a:tableStyleId>" + kDefaultTableStyle + "</a:tableStyleId></a:tblPr><a:tblGrid>" + grid + "</a:tblGrid>" + body +
        "</a:tbl></a:graphicData></a:graphic></p:graphicFrame>");
    json step = edit;
    step["shape"] = id;
    for (const auto name : {"row", "column", "match"}) step.erase(name);
    if (const auto style = text_format(edit); !style.empty()) format_text(package, step, style);
    return "slide " + std::to_string(index + 1) + ": added table, shape " + std::to_string(id);
}

Done change_table(PptxPackage& package, const std::string& action, const json& edit) {
    const auto target = find_target(edit, package);
    require_plain(target);
    if (target.shape->table < 0) fail(target.where + " is not a table");
    require_unmerged(target);
    const auto& doc = target.slide.doc;
    const auto rows = doc.children(target.shape->table, "tr");
    const int grid_node = doc.child(target.shape->table, "tblGrid");
    const auto grid = grid_node < 0 ? std::vector<int>{} : doc.children(grid_node, "gridCol");
    if (rows.empty() || grid.empty()) fail(target.where + " has no cells");
    const auto texts = texts_param(edit, "texts");
    const int frame = transform_node(doc, target.shape->node);
    const int extent = frame < 0 ? -1 : doc.child(frame, "ext");
    if (extent < 0) fail(target.where + " has no size");
    // 参数从 1 数;插入时是「插在它后面」,0 是最前面,不给是最后。
    const auto place = [&edit](const char* name, std::size_t count, bool insert) {
        const int value = present(edit, name) || !insert ? whole_param(edit, name) : static_cast<int>(count);
        if (value < (insert ? 0 : 1) || static_cast<std::size_t>(value) > count) {
            fail(std::string(name) + " must be from " + (insert ? "0" : "1") + " to " + std::to_string(count));
        }
        return static_cast<std::size_t>(value);
    };
    const auto node = [&doc](int index) -> const XmlNode& { return doc.node(index); };
    std::vector<XmlEdit> edits;
    double height = number(node(extent), "cy");
    const auto table = XmlDocument::parse(node_xml(doc, target.shape->table));
    if (!table) fail(target.where + " cannot be changed");
    std::string done;
    if (action == "add_table_row") {
        const auto after = place("row", rows.size(), true);
        // 表头的格式不该传给新的一行。
        const int model = rows[after == 0 ? std::min<std::size_t>(1, rows.size() - 1) : after == 1 && rows.size() > 1 ? 1 : after - 1];
        const auto cells = doc.children(model, "tc");
        std::string xml = doc.text().substr(node(model).begin, node(cells.front()).begin - node(model).begin);
        for (std::size_t i = 0; i < cells.size(); ++i) xml += cell_like(doc, cells[i], i < texts.size() ? texts[i] : std::string{});
        xml += doc.text().substr(node(cells.back()).end, node(model).end - node(cells.back()).end);
        const auto spot = after == 0 ? node(rows.front()).begin : node(rows[after - 1]).end;
        edits.push_back({spot, spot, with_fresh_mark(std::move(xml), *table, "rowId")});
        height += number(node(model), "h");
        done = "row " + std::to_string(after + 1) + " added";
    } else if (action == "delete_table_row") {
        const auto row = place("row", rows.size(), false);
        if (rows.size() == 1) fail("the last row cannot be deleted; delete the table instead");
        edits.push_back(remove_node_edit(node(rows[row - 1])));
        height -= number(node(rows[row - 1]), "h");
        done = "row " + std::to_string(row) + " deleted";
    } else {
        const bool insert = action == "add_table_column";
        const auto column = place("column", grid.size(), insert);
        if (!insert && grid.size() == 1) fail("the last column cannot be deleted; delete the table instead");
        const std::size_t model = insert ? (column == 0 ? 0 : column - 1) : column - 1;
        double total = 0;
        double kept = 0;
        for (std::size_t i = 0; i < grid.size(); ++i) {
            total += number(node(grid[i]), "w");
            if (insert || i != model) kept += number(node(grid[i]), "w");
        }
        // 表格总宽不变:新列占平均宽度,其它列按比例让出来;删掉的列由其它列补上。
        const double fresh = insert ? total / static_cast<double>(grid.size() + 1) : 0;
        const double scale = kept > 0 ? (total - fresh) / kept : 1;
        for (std::size_t i = 0; i < grid.size(); ++i) {
            if (!insert && i == model) {
                edits.push_back(remove_node_edit(node(grid[i])));
                continue;
            }
            edits.push_back(set_attribute_edit(node(grid[i]), "w", whole_text(number(node(grid[i]), "w") * scale)));
        }
        if (insert) {
            auto xml = with_fresh_mark(with_attribute(node_xml(doc, grid[model]), "w", whole_text(fresh)), *table, "colId");
            const auto spot = column == 0 ? node(grid.front()).begin : node(grid[model]).end;
            edits.push_back({spot, spot, std::move(xml)});
        }
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto cells = doc.children(rows[i], "tc");
            if (model >= cells.size()) fail(target.where + " has uneven rows and cannot be changed here");
            if (!insert) {
                edits.push_back(remove_node_edit(node(cells[model])));
                continue;
            }
            const auto spot = column == 0 ? node(cells.front()).begin : node(cells[model]).end;
            edits.push_back({spot, spot, cell_like(doc, cells[model], i < texts.size() ? texts[i] : std::string{})});
        }
        done = "column " + std::to_string(insert ? column + 1 : column) + (insert ? " added" : " deleted");
    }
    edits.push_back(set_attribute_edit(node(extent), "cy", whole_text(std::max(0.0, height))));
    write_slide(package, target.slide, std::move(edits));
    return target.where + ": " + done;
}

} // namespace acecode::slides::edit

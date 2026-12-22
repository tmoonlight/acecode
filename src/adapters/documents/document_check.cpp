#include "document_check.hpp"

#include "ooxml/package_check.hpp"
#include "ooxml/xml_elements.hpp"
#include "workbook.hpp"

#include <algorithm>
#include <set>

namespace acecode::documents {
namespace {

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

bool is_xml(const std::string& part) { return ends_with(part, ".xml") || ends_with(part, ".rels") || ends_with(part, ".vml"); }

// 正文、单元格都必须以段落收尾,否则 Word 打不开。
void check_blocks(const XmlDocument& doc, std::vector<std::string>& problems) {
    for (const int cell : doc.descendants(doc.root(), "tc")) {
        const auto& children = doc.node(cell).children;
        int last = children.empty() ? -1 : children.back();
        while (last >= 0 && (doc.node(last).local == "sdt" || doc.node(last).local == "sdtContent" || doc.node(last).local == "customXml")) {
            const auto& inner = doc.node(last).children;
            last = inner.empty() ? -1 : inner.back();
        }
        // 单元格末尾可以有书签、批注这类零长度的标记,往前找到第一个块。
        for (auto it = children.rbegin(); last >= 0 && it != children.rend(); ++it) {
            const auto local = doc.node(*it).local;
            if (local == "p" || local == "tbl" || local == "sdt" || local == "tcPr") {
                if (local != "sdt") last = *it;
                break;
            }
        }
        if (last < 0 || doc.node(last).local != "p") problems.push_back("table cell does not end with a paragraph: offset " + std::to_string(doc.node(cell).begin));
    }
}

std::set<std::string> ids_of(const XmlDocument& doc, std::string_view element, std::vector<std::string>* repeated = nullptr) {
    std::set<std::string> out;
    for (const int index : doc.descendants(doc.root(), element)) {
        const auto& node = doc.node(index);
        const auto id = node.value(name_prefix(node) + "id");
        if (!out.insert(id).second && repeated) repeated->push_back(id);
    }
    return out;
}

void check_comments(const Package& package, const std::string& part, const XmlDocument& doc, std::vector<std::string>& problems) {
    std::set<std::string> known;
    std::vector<std::string> repeated;
    for (const auto& link : package.relationships(part)) {
        if (link.external || !ends_with(link.type, "/comments")) continue;
        const auto raw = package.read(link.target);
        if (const auto comments = raw ? XmlDocument::parse(*raw) : std::nullopt) known = ids_of(*comments, "comment", &repeated);
    }
    for (const auto& id : repeated) problems.push_back("comment id used twice: " + id);
    for (const auto* element : {"commentRangeStart", "commentRangeEnd", "commentReference"}) {
        for (const auto& id : ids_of(doc, element)) if (!known.count(id)) problems.push_back("comment is missing: " + std::string(element) + " " + id);
    }
}

void check_sheet(const Workbook& workbook, int index, const Package& package, std::vector<std::string>& problems) {
    const auto& info = workbook.sheets()[static_cast<std::size_t>(index)];
    std::string error;
    const auto* sheet = workbook.sheet(index, &error);
    if (!sheet) {
        problems.push_back("unreadable worksheet: " + info.name + " " + error);
        return;
    }
    check_part(package, info.part, sheet->frame(), problems);
    for (const auto& cell : sheet->cells()) {
        if (cell.style >= workbook.styles().count()) problems.push_back("unknown cell format: " + info.name + " " + cell_name(cell.at));
        if (cell.formula == SheetCell::Formula::Shared && !workbook.shared_master(*sheet, cell)) {
            problems.push_back("shared formula without its first cell: " + info.name + " " + cell_name(cell.at));
        }
    }
    for (const auto& table : workbook.tables()) {
        if (table.sheet != index || !table.header_rows) continue;
        for (std::size_t i = 0; i < table.columns.size(); ++i) {
            const auto* cell = sheet->find({table.range.first.row, table.range.first.column + static_cast<int>(i)});
            const auto shown = cell ? workbook.value(*sheet, *cell).text : std::string{};
            if (shown != table.columns[i]) problems.push_back("table heading does not match: " + table.name + " " + table.columns[i]);
        }
    }
}

std::vector<std::string> problems_of(const Package& package, const std::set<std::string>& parts) {
    std::vector<std::string> problems;
    check_content_types(package, true, problems);
    const auto document = package.main_part("document");
    std::set<std::string> sheets;
    if (document.empty()) {
        std::string error;
        const auto workbook = Workbook::load(package, &error);
        if (!workbook) return {"unreadable workbook: " + error};
        std::set<std::string> names;
        for (std::size_t i = 0; i < workbook->sheets().size(); ++i) {
            const auto& sheet = workbook->sheets()[i];
            if (sheet.part.empty() || !package.has(sheet.part)) problems.push_back("missing worksheet: " + sheet.name);
            else if (sheet.worksheet) {
                sheets.insert(sheet.part);
                // 只改了表格部件时,列名也要与这张表的单元格对得上。
                const auto& tables = workbook->tables();
                const bool table_changed = std::any_of(tables.begin(), tables.end(), [&parts, i](const WorkbookTable& table) {
                    return table.sheet == static_cast<int>(i) && parts.count(table.part);
                });
                if (table_changed || parts.count(sheet.part)) check_sheet(*workbook, static_cast<int>(i), package, problems);
            }
        }
    }
    for (const auto& part : parts) {
        if (!package.has(part) || !is_xml(part) || sheets.count(part) || part == "[Content_Types].xml") continue;
        const auto raw = package.read(part);
        const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
        if (!doc) {
            problems.push_back("unreadable XML: " + part);
            continue;
        }
        check_part(package, part, *doc, problems);
        if (part != document) continue;
        check_blocks(*doc, problems);
        check_comments(package, part, *doc, problems);
    }
    return problems;
}

} // namespace

CheckedDocument check_for_save(std::string bytes, const std::string& baseline) {
    CheckedDocument out;
    const auto package = Package::open(bytes, &out.error);
    if (!package) return out;
    if (package->main_part("document").empty() && package->main_part("workbook").empty()) {
        out.error = "not a Word document or Excel workbook";
        return out;
    }
    const auto before = Package::open(baseline);
    std::set<std::string> parts;
    for (const auto& part : package->parts()) if (!before || !before->has(part) || before->read(part) != package->read(part)) parts.insert(part);
    // 关系表变了,用它的那个部件也要查。
    for (const auto& part : package->parts()) if (parts.count(relationships_part(part))) parts.insert(part);
    out.problems = problems_of(*package, parts);
    if (!out.problems.empty() && before) out.problems = added_problems(std::move(out.problems), problems_of(*before, parts));
    if (out.problems.empty()) out.bytes = std::move(bytes);
    return out;
}

} // namespace acecode::documents

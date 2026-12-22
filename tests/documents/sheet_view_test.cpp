// 覆盖表格预览要的内容(src/adapters/documents/sheet_view.cpp、cell_looks.cpp)。样例说明见 sheet_edit_test.cpp。
#include "test_support/documents_fixture.hpp"
#include "documents/sheet_edit.hpp"
#include "documents/sheet_view.hpp"

using namespace acecode_test::documents;

namespace {

json view_of(const std::string& bytes) {
    std::string error;
    const auto package = open_workbook(bytes, &error);
    const auto workbook = package ? Workbook::load(*package, &error) : nullptr;
    EXPECT_TRUE(workbook) << error;
    return workbook ? workbook_view(*package, *workbook) : json::object();
}

json cell_at(const json& cells, int row, int column) {
    for (const auto& cell : cells) if (cell[0] == row && cell[1] == column) return cell;
    return nullptr;
}

json look_of(const json& view, int sheet, int row, int column) {
    const auto cell = cell_at(view["sheets"][static_cast<std::size_t>(sheet)]["cells"], row, column);
    return cell.is_null() ? cell : view["styles"][cell[2].get<std::size_t>()];
}

json format(const char* range, json change) {
    change.update({{"action", "format"}, {"sheet", "销售"}, {"range", range}});
    return change;
}

} // namespace

// 场景:打开样例。期望:值是原值不是显示的文字,公式给原文,合并、隐藏和行列大小都在;
// 没有结果的公式标成「?」,页面据此写「待重算」。
TEST(DocumentsSheetView, ListsCellsWithValuesAndFormulas) {
    const auto view = view_of(fixture("features.xlsx"));
    ASSERT_EQ(view["sheets"].size(), 4u);
    const auto& sales = view["sheets"][0];
    EXPECT_EQ(sales["name"], "销售");
    EXPECT_EQ(cell_at(sales["cells"], 1, 1)[3], "s");
    EXPECT_EQ(cell_at(sales["cells"], 1, 1)[4], "地区");
    EXPECT_EQ(cell_at(sales["cells"], 2, 3)[4], 3.5);
    const auto total = cell_at(sales["cells"], 2, 4);
    EXPECT_EQ(total[4], 42);
    EXPECT_EQ(total[5], "销售表[[#This Row],[数量]]*销售表[[#This Row],[单价]]");
    EXPECT_EQ(cell_at(sales["cells"], 2, 5)[4], 46377) << "日期给序号,格式另给";
    EXPECT_EQ(cell_at(sales["cells"], 5, 7)[3], "b");
    EXPECT_EQ(cell_at(sales["cells"], 6, 7)[3], "e");
    EXPECT_EQ(cell_at(sales["cells"], 10, 2)[5], "B3/B$8") << "共享公式要换算到这一格";
    EXPECT_EQ(sales["merges"], json::array({"G1:H1"}));
    EXPECT_FALSE(sales["columns"].empty());
    EXPECT_GT(sales["row_height"].get<double>(), 10);
    EXPECT_FALSE(look_of(view, 0, 2, 5).value("format", "").empty());

    const auto edited = edit_sheet(fixture("features.xlsx"), json::array({{{"action", "set_cells"}, {"sheet", "销售"}, {"cell", "B2"}, {"values", 13}}}));
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto after = view_of(edited.bytes);
    const auto pending = cell_at(after["sheets"][0]["cells"], 2, 4);
    if (pending[4].is_null()) EXPECT_EQ(pending[3], "?");
}

// 场景:设了各种格式的单元格,包括没有内容、只有底色和边框的。
// 期望:都写成能直接画的样子;主题色和深浅换算成具体颜色。样例主题的着色 1 浅 40% 在本机 Excel 里是 #45B0E1,
// 我们用浮点算,差一级;更多颜色由 tests/scripts/office_looks.py 与 Excel 逐个比较。
TEST(DocumentsSheetView, TurnsFormatsIntoColorsAndBorders) {
    auto edited = edit_sheet(fixture("features.xlsx"), json::array({
        format("A2", {{"bold", true}, {"italic", true}, {"underline", true}, {"strike", true}, {"size", 14}, {"color", "#C00000"}, {"align", "center"}, {"wrap", true}}),
        format("J20", {{"fill", "#FFF2CC"}}),
        format("B9", {{"number_format", "0.00%"}}),
    }));
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto view = view_of(edited.bytes);
    const auto look = look_of(view, 0, 2, 1);
    for (const auto* key : {"bold", "italic", "underline", "strike", "wrap"}) EXPECT_EQ(look.value(key, false), true) << key;
    EXPECT_EQ(look["size"], 14);
    EXPECT_EQ(look["color"], "#C00000");
    EXPECT_EQ(look["align"], "center");
    EXPECT_EQ(look_of(view, 0, 20, 10)["fill"], "#FFF2CC") << "没有内容但看得见的格子也要给";
    EXPECT_EQ(look_of(view, 0, 9, 2)["format"], "0.00%");

    const std::string rows = "<row r=\"1\" ht=\"30\" customHeight=\"1\"><c r=\"A1\" s=\"1\"/><c r=\"B1\" s=\"2\"><v>46377</v></c><c r=\"C1\" s=\"3\"/></row><row r=\"2\" hidden=\"1\"/>";
    auto bytes = simple_workbook({{"数据", rows, ""}});
    const auto package = Package::open(bytes);
    const auto source = Package::open(fixture("features.xlsx"));
    package->write("xl/styles.xml", "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><fonts><font><sz val=\"11\"/><name val=\"等线\"/></font></fonts>"
        "<fills><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"solid\"><fgColor theme=\"4\" tint=\"0.39997558519241921\"/></patternFill></fill>"
        "<fill><patternFill patternType=\"solid\"><fgColor indexed=\"13\"/></patternFill></fill></fills>"
        "<borders><border/><border><left style=\"thin\"><color auto=\"1\"/></left><top style=\"double\"><color rgb=\"FF00B050\"/></top></border></borders>"
        "<cellXfs><xf/><xf fillId=\"1\" borderId=\"1\"/><xf numFmtId=\"14\"/><xf fillId=\"2\"/></cellXfs></styleSheet>");
    package->write("xl/theme/theme1.xml", source->read("xl/theme/theme1.xml").value_or(""));
    auto links = package->read("xl/_rels/workbook.xml.rels").value_or("");
    ASSERT_NE(links.find("</Relationships>"), std::string::npos);
    const auto link = [](const char* id, const char* kind, const char* target) {
        return std::string("<Relationship Id=\"") + id + "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/" + kind + "\" Target=\"" + target + "\"/>";
    };
    links.insert(links.find("</Relationships>"), (links.find("/styles\"") == std::string::npos ? link("rIdS", "styles", "styles.xml") : "") + link("rIdT", "theme", "theme/theme1.xml"));
    package->write("xl/_rels/workbook.xml.rels", links);
    const auto made = view_of(package->save().value_or(""));
    const auto& styles = made["styles"];
    ASSERT_EQ(styles.size(), 4u) << made;
    EXPECT_EQ(styles[1]["fill"], "#46B1E1");
    EXPECT_EQ(styles[1]["border"]["left"], json::array({"thin", "#000000"}));
    EXPECT_EQ(styles[1]["border"]["top"], json::array({"double", "#00B050"}));
    EXPECT_FALSE(styles[1]["border"].contains("right"));
    EXPECT_EQ(styles[2]["format"], "yyyy/m/d");
    EXPECT_EQ(styles[3]["fill"], "#FFFF00");
    EXPECT_EQ(made["sheets"][0]["rows"], json::array({{1, 30, false}, {2, nullptr, true}}));
}

// 场景:改一格、设一格格式、清空一格,再撤销。期望:只列出动过的格子和受影响的公式;加了新格式时连格式表一起给;
// 列出来的内容套在旧的上面,与整份重读得到的一样。
TEST(DocumentsSheetView, ListsOnlyWhatOneEditChanged) {
    const auto before = fixture("features.xlsx");
    const auto apply = [](json view, const json& changes) {
        if (changes.contains("styles")) view["styles"] = changes["styles"];
        for (const auto& sheet : changes["sheets"]) {
            for (auto& item : view["sheets"]) {
                if (item["name"] != sheet["name"]) continue;
                std::map<std::pair<int, int>, json> cells;
                for (const auto& cell : item["cells"]) cells[{cell[0], cell[1]}] = cell;
                for (const auto& cell : sheet["cells"]) {
                    if (cell[3] == "" && cell[2] == 0) cells.erase({cell[0], cell[1]});
                    else cells[{cell[0], cell[1]}] = cell;
                }
                item["cells"] = json::array();
                for (auto& [at, cell] : cells) item["cells"].push_back(cell);
            }
        }
        // 没有内容、也看不出格式的格子,整份读的时候不给。
        for (auto& sheet : view["sheets"]) {
            auto& cells = sheet["cells"];
            for (auto it = cells.begin(); it != cells.end();) {
                const auto& look = view["styles"][(*it)[2].get<std::size_t>()];
                it = (*it)[3] == "" && !look.contains("fill") && !look.contains("border") ? cells.erase(it) : std::next(it);
            }
        }
        return view;
    };
    const auto edited = edit_sheet(before, json::array({
        {{"action", "set_cells"}, {"sheet", "销售"}, {"cell", "B2"}, {"values", 13}},
        {{"action", "clear"}, {"sheet", "销售"}, {"range", "G4"}},
        format("A20", {{"fill", "#FFF2CC"}}),
    }));
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto changes = workbook_changes(before, edited.bytes);
    ASSERT_TRUE(changes);
    EXPECT_TRUE(changes->contains("styles"));
    std::size_t count = 0;
    for (const auto& sheet : (*changes)["sheets"]) count += sheet["cells"].size();
    EXPECT_GT(count, 3u);
    EXPECT_LT(count, 40u) << *changes;
    EXPECT_EQ(cell_at((*changes)["sheets"][0]["cells"], 3, 2), json(nullptr)) << "没动的格子不列";
    EXPECT_EQ(apply(view_of(before), *changes)["sheets"], view_of(edited.bytes)["sheets"]);

    const auto back = workbook_changes(edited.bytes, before);
    ASSERT_TRUE(back);
    EXPECT_EQ(apply(view_of(edited.bytes), *back)["sheets"], view_of(before)["sheets"]);
    EXPECT_EQ(workbook_changes(before, before).value()["sheets"], json::array());
    EXPECT_FALSE(workbook_changes(before, fixture("features.docx"))) << "说不清楚就让页面整份重读";
}

// 批量:把一批真实文件的预览内容留下来,由 tests/scripts/office_looks.py 与 Excel 逐格比较。
TEST(DocumentsSheetViewSamples, WritesViews) {
    const char* folder = std::getenv("ACE_DOCUMENTS_SAMPLES");
    const char* out = std::getenv("ACE_DOCUMENTS_VIEWS");
    if (!folder || !out) GTEST_SKIP() << "set ACE_DOCUMENTS_SAMPLES and ACE_DOCUMENTS_VIEWS";
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        const auto extension = entry.path().extension();
        if (extension != ".xlsx" && extension != ".xlsm") continue;
        std::string error;
        const auto package = open_workbook(read_bytes(entry.path()), &error);
        const auto workbook = package ? Workbook::load(*package, &error) : nullptr;
        if (!workbook) continue;
        auto name = entry.path().filename();
        name += ".json";
        std::ofstream(std::filesystem::path(out) / name, std::ios::binary) << workbook_view(*package, *workbook).dump(-1, ' ', false, json::error_handler_t::replace);
    }
}

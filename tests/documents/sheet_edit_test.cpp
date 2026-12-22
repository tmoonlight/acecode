// 覆盖 Excel 的读取和修改指令(src/adapters/documents/sheet_*.cpp)。样例 features.xlsx 由本机 Excel 生成:
// 「销售」有表格(带本行公式)、共享公式、合并单元格、旧式备注、新式批注、条件格式、数据验证和图表;
// 「汇总 表」有跨表引用、名称、INDIRECT、数组公式、动态数组、二维共享公式;「透视」有数据透视表;「隐藏页」隐藏。
#include "test_support/documents_fixture.hpp"
#include "documents/sheet_edit.hpp"

using namespace acecode_test::documents;

namespace {

std::string xlsx() { return fixture("features.xlsx"); }
json set(const char* sheet, const char* cell, json values) {
    return {{"action", "set_cells"}, {"sheet", sheet}, {"cell", cell}, {"values", std::move(values)}};
}
std::string error_of(const std::string& source, const json& one) {
    const auto edited = edit_sheet(source, json::array({one}));
    EXPECT_FALSE(edited.result.ok) << one;
    return edited.result.error;
}
std::string describe(const std::string& bytes, const std::string& sheet, const std::string& range = "", std::size_t limit = 1 << 20) {
    const auto package = Package::open(bytes);
    std::string error;
    const auto workbook = Workbook::load(*package, &error);
    const auto area = range.empty() ? std::optional<CellRange>{} : parse_range(range);
    return describe_workbook(*workbook, sheet.empty() ? 0 : workbook->find_sheet(sheet), area, limit, error).value_or(error);
}

} // namespace

// 场景:读第一张表。期望:列出全部工作表(隐藏的标明)、名称、表格、合并区域、数字格式;日期写成日期而不是序号;
// 像数字的文字前面有单引号;公式后面跟着结果,表格里的本行引用照 Excel 界面的写法。
TEST(DocumentsSheetRead, DescribesSheetsTablesAndCells) {
    const auto text = describe(xlsx(), "");
    EXPECT_EQ(text.rfind("Sheets: \"销售\", \"汇总 表\", \"透视\", \"隐藏页\" (hidden)\nNames: 总数 = 销售!$B$8\n\n"
                         "Sheet \"销售\", cells with content: A1:G12\nTable 销售表 A1:E5\nMerged: G1:H1\n", 0), 0u) << text;
    EXPECT_NE(text.find("Number formats: "), std::string::npos);
    EXPECT_NE(text.find("E2:E5 yyyy"), std::string::npos) << text;
    EXPECT_NE(text.find("A2: 华东 | B2: 12 | C2: 3.5 | D2: =销售表[[#This Row],[数量]]*销售表[[#This Row],[单价]] → 42 | E2: 2026-12-21\n"), std::string::npos) << text;
    EXPECT_NE(text.find("G3: '00123"), std::string::npos);
    EXPECT_NE(text.find("G4: \"第一行\\n第二行\""), std::string::npos);
    EXPECT_NE(text.find("G5: TRUE"), std::string::npos);
    EXPECT_NE(text.find("G6: =1/0 → #DIV/0!"), std::string::npos);
    EXPECT_NE(text.find("B10: =B3/B$8 → 0.177777777777778"), std::string::npos) << "共享公式要换算到这一格";
}

// 场景:公式用了新函数和数组。期望:去掉文件里的 _xlfn 前缀;透视表标明不能改。
TEST(DocumentsSheetRead, ShowsFormulasTheWayExcelDoes) {
    EXPECT_EQ(cell(xlsx(), "汇总 表", "H1"), "=SORT(销售!B2:B5) → 5");
    EXPECT_EQ(cell(xlsx(), "汇总 表", "L6"), "=ROW()*COLUMN()+$D6 → 72");
    EXPECT_NE(describe(xlsx(), "透视").find("(cannot be edited)"), std::string::npos);
}

// 场景:内容超过上限。期望:停在一行的边界,写明接着读哪一片。
TEST(DocumentsSheetRead, SaysWhereItStopped) {
    std::string rows;
    for (int row = 1; row <= 500; ++row) rows += "<row r=\"" + std::to_string(row) + "\"><c r=\"A" + std::to_string(row) + "\"><v>" + std::to_string(row) + "</v></c></row>";
    const auto text = describe(simple_workbook({{"数据", rows, ""}}), "", "", 600);
    EXPECT_LT(text.size(), 900u);
    const auto at = text.find("(stopped here; continue with range \"A");
    ASSERT_NE(at, std::string::npos) << text;
    EXPECT_NE(text.find(":A500\")", at), std::string::npos);
}

// 场景:改一个被公式引用的数。期望:只动这张表、有受影响公式的另一张表和 workbook.xml;图表、透视表、批注、共享文字等逐字节不变;
// 受影响的公式换成新结果,算不了的(INDIRECT、动态数组)去掉旧结果并说明;没受影响的不动;workbook.xml 写上打开时全部重算。
TEST(DocumentsSheetEdit, ChangesOneCellAndUpdatesTheFormulas) {
    const auto edited = edit_sheet(xlsx(), {set("销售", "B2", 100)});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(changed_parts(xlsx(), edited.bytes), (std::set<std::string>{"xl/workbook.xml", "xl/worksheets/sheet1.xml", "xl/worksheets/sheet2.xml"}));
    EXPECT_NE(part_of(edited.bytes, "xl/workbook.xml").find("fullCalcOnLoad=\"1\""), std::string::npos);
    EXPECT_EQ(cell(edited.bytes, "销售", "B2"), "100");
    const auto result = [&edited](const char* sheet, const char* address) {
        const auto text = cell(edited.bytes, sheet, address);
        const auto at = text.find(" → ");
        return at == std::string::npos ? text : text.substr(at + std::string(" → ").size());
    };
    EXPECT_EQ(result("销售", "D2"), "350") << "表格的本行公式";
    EXPECT_EQ(result("销售", "B8"), "133");
    EXPECT_EQ(result("销售", "D8"), "474");
    EXPECT_EQ(result("销售", "B9"), "0.75187969924812") << "共享公式";
    EXPECT_EQ(result("销售", "B12"), "0.037593984962406");
    EXPECT_EQ(result("汇总 表", "B1"), "266") << "别的工作表";
    EXPECT_EQ(result("汇总 表", "B2"), "134") << "经过名称";
    EXPECT_EQ(result("汇总 表", "B3"), "400") << "下游的下游";
    for (const auto* address : {"B4", "H1"}) EXPECT_EQ(result("汇总 表", address), "not calculated yet") << address;
    EXPECT_NE(cell(edited.bytes, "销售", "D3").find("→ 34"), std::string::npos) << "别的行的公式没受影响";
    EXPECT_EQ(cell(edited.bytes, "汇总 表", "B5"), "=SUM(D1:D3) → 6");
    EXPECT_EQ(cell(edited.bytes, "汇总 表", "H3"), "") << "动态数组铺开的旧结果也要去掉";
    ASSERT_EQ(edited.result.warnings.size(), 1u);
    EXPECT_NE(edited.result.warnings.front().find("2 formulas depend"), std::string::npos) << edited.result.warnings.front();
    EXPECT_NE(edited.result.warnings.front().find("汇总 表!B4, H1"), std::string::npos) << edited.result.warnings.front();
    EXPECT_NE(edited.result.after.find("10 formulas were recalculated: 销售!D2 = 350; 销售!B8 = 133;"), std::string::npos) << edited.result.after;
    // 条件格式、数据验证、图表引用都在。
    const auto sheet = part_of(edited.bytes, "xl/worksheets/sheet1.xml");
    const auto before = part_of(xlsx(), "xl/worksheets/sheet1.xml");
    EXPECT_EQ(sheet.substr(sheet.find("</sheetData>")), before.substr(before.find("</sheetData>")));
}

// 场景:写进去的值与原来一样。期望:文件不变,公式结果也不动。
TEST(DocumentsSheetEdit, SameValueChangesNothing) {
    const auto edited = edit_sheet(xlsx(), {set("销售", "B2", 12), set("销售", "A2", "华东"), set("销售", "E2", "2026-12-21")});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(edited.bytes, xlsx());
}

// 场景:一次写不同类型:编号(像数字的文字)、数字、日期、布尔、公式、清空、带换行的文字。
// 期望:类型都对;日期补上日期格式,换行的打开自动换行;沿用的行列格式不丢。
TEST(DocumentsSheetEdit, KeepsValueTypes) {
    const auto edited = edit_sheet(xlsx(), {set("隐藏页", "B2", {{"00123", 7, "2026-12-22", true}, {"=SUM(C2,1)", nullptr, "两行\n文字", "'=不是公式"}, {"2026-12-22 13:45", -0.25, "", "a&b<c>"}})});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(cell(edited.bytes, "隐藏页", "B2:E2"), "'00123 | C2: 7 | D2: 2026-12-22 | E2: TRUE");
    EXPECT_EQ(cell(edited.bytes, "隐藏页", "B3:E3"), "=SUM(C2,1) → 8 | D3: \"两行\\n文字\" | E3: '=不是公式");
    EXPECT_EQ(cell(edited.bytes, "隐藏页", "B4:E4"), "2026-12-22 13:45 | C4: -0.25 | E4: a&b<c>");
    EXPECT_EQ(changed_parts(xlsx(), edited.bytes).count("xl/sharedStrings.xml"), 0u);
    const auto xml = part_of(edited.bytes, "xl/worksheets/sheet4.xml");
    EXPECT_NE(xml.find("<dimension ref=\"A1:E4\"/>"), std::string::npos) << xml;
    EXPECT_NE(xml.find("<v>46378</v>"), std::string::npos);
}

// 场景:工作簿用 1904 日期系统(早年 Mac 版的默认)。期望:同一天写成那套系统的序号,读出来还是同一天。
TEST(DocumentsSheetEdit, UsesTheDateSystemOfTheWorkbook) {
    const auto source = simple_workbook({{"表", "<row r=\"1\"><c r=\"A1\"><v>1</v></c></row>", ""}}, "", "<workbookPr date1904=\"1\"/>");
    const auto edited = edit_sheet(source, {{{"action", "set_cells"}, {"cell", "B1"}, {"values", "2026-12-22"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_NE(part_of(edited.bytes, "xl/worksheets/sheet1.xml").find("<v>44916</v>"), std::string::npos) << part_of(edited.bytes, "xl/worksheets/sheet1.xml");
    EXPECT_EQ(cell(edited.bytes, "表", "B1"), "2026-12-22");
}

// 场景:改掉共享公式写着原文的那一格(只有它存着公式,别的格靠它推算)。
// 期望:原文移交给下一格并平移引用,其余各格的公式不变 —— 不处理的话 Excel 打开时这一串全部丢失。
TEST(DocumentsSheetEdit, HandsOverASharedFormula) {
    const auto edited = edit_sheet(xlsx(), {set("销售", "B9", 1), set("汇总 表", "J1", "x"), set("汇总 表", "K1", 5)});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_NE(part_of(edited.bytes, "xl/worksheets/sheet1.xml").find("<f t=\"shared\" ref=\"B10:B12\" si=\"0\">B3/B$8</f>"), std::string::npos);
    EXPECT_EQ(cell(edited.bytes, "销售", "B12").rfind("=B5/B$8", 0), 0u);
    EXPECT_EQ(cell(edited.bytes, "汇总 表", "L1"), "=ROW()*COLUMN()+$D1 → 13");
    EXPECT_EQ(cell(edited.bytes, "汇总 表", "J6"), "=ROW()*COLUMN()+$D6 → 60");
    EXPECT_FALSE(Package::open(edited.bytes)->has("xl/calcChain.xml")) << "公式少了,计算顺序表要去掉让 Excel 重建";
    EXPECT_EQ(part_of(edited.bytes, "[Content_Types].xml").find("calcChain"), std::string::npos);
}

// 场景:改表格的列标题。期望:表格部件里的列名同步(不同步 Excel 会报修复);与别的列重名、清空、被公式按名字引用时拒绝。
TEST(DocumentsSheetEdit, KeepsTableHeadingsInStep) {
    const auto edited = edit_sheet(xlsx(), {set("销售", "A1", "大区")});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_NE(part_of(edited.bytes, "xl/tables/table1.xml").find("name=\"大区\""), std::string::npos);
    EXPECT_NE(error_of(xlsx(), set("销售", "A1", "单价")).find("already used by another column"), std::string::npos);
    EXPECT_NE(error_of(xlsx(), set("销售", "B1", "件数")).find("formulas refer to by name"), std::string::npos);
    EXPECT_NE(error_of(xlsx(), {{"action", "clear"}, {"sheet", "销售"}, {"range", "A1:A3"}}).find("cannot be empty"), std::string::npos);
}

// 场景:目标位置不能单独改。期望:逐条说明原因和该写哪里:合并区域里面、数组公式的一部分、透视表、不存在的工作表、受保护的工作表。
TEST(DocumentsSheetEdit, RefusesWhatItCannotDoSafely) {
    EXPECT_EQ(error_of(xlsx(), set("销售", "H1", "x")), "edit 1: 销售!H1 is inside the merged cells G1:H1; write to G1 instead");
    EXPECT_NE(error_of(xlsx(), set("汇总 表", "F2", 1)).find("array formula in F1:F3"), std::string::npos);
    EXPECT_NE(error_of(xlsx(), set("汇总 表", "H1", 1)).find("array formula in H1:H4"), std::string::npos);
    EXPECT_NE(error_of(xlsx(), set("透视", "A4", "x")).find("pivot table"), std::string::npos);
    EXPECT_EQ(error_of(xlsx(), set("没有", "A1", 1)), "edit 1: there is no sheet \"没有\"; the workbook has 销售, 汇总 表, 透视, 隐藏页");
    EXPECT_NE(error_of(xlsx(), {{"action", "set_cells"}, {"cell", "A1"}, {"values", 1}}).find("sheet is missing"), std::string::npos);
    const auto locked = simple_workbook({{"表", "<row r=\"1\"><c r=\"A1\"><v>1</v></c></row>", "<sheetProtection sheet=\"1\"/>"}});
    EXPECT_NE(error_of(locked, set("表", "A1", 2)).find("sheet is protected"), std::string::npos);
}

// 场景:整片数组公式一起清空。期望:允许,这是唯一能去掉它的办法。
TEST(DocumentsSheetEdit, ClearsAWholeArrayFormula) {
    const auto edited = edit_sheet(xlsx(), {{{"action", "clear"}, {"sheet", "汇总 表"}, {"range", "F1:F3"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(cell(edited.bytes, "汇总 表", "F1:F3"), "");
}

// 场景:写进去的公式有毛病。期望:存盘之前就拒绝并说清哪里不对 —— 这些公式写进文件后 Excel 会说文件损坏或显示 #NAME?。
TEST(DocumentsSheetEdit, ChecksFormulasBeforeSaving) {
    const auto why = [](const char* formula) { return error_of(xlsx(), set("销售", "J1", formula)); };
    EXPECT_NE(why("=SUM(B2:B5").find("cannot be read"), std::string::npos);
    EXPECT_NE(why("=B2+").find("cannot be read"), std::string::npos);
    EXPECT_NE(why("=IF(B2>1)").find("J1: "), std::string::npos);
    EXPECT_NE(why("=不存在!A1").find("no sheet \"不存在\""), std::string::npos);
    EXPECT_NE(why("=SUM(别的表[数量])").find("no table \"别的表\""), std::string::npos);
    EXPECT_NE(why("=SUM(销售表[没有])").find("has no column \"没有\""), std::string::npos);
    EXPECT_NE(why("=J1+1").find("refers to its own cell"), std::string::npos);
    EXPECT_NE(why("=UNIQUE(A2:A5)").find("fills several cells"), std::string::npos);
    EXPECT_NE(why("=[2]Sheet1!A1").find("other workbooks"), std::string::npos);
}

// 场景:公式里用了 2010 年以后的函数和表格本行引用。期望:写成文件要求的写法,读回来是界面上的写法。
TEST(DocumentsSheetEdit, StoresNewFunctionsWithTheirPrefix) {
    const auto edited = edit_sheet(xlsx(), {set("销售", "J1", "=XLOOKUP(\"华东\",A2:A5,B2:B5)"), set("销售", "D3", "=[@数量]*[@单价]*2")});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto xml = part_of(edited.bytes, "xl/worksheets/sheet1.xml");
    EXPECT_NE(xml.find("<f>_xlfn.XLOOKUP(\"华东\",A2:A5,B2:B5)</f>"), std::string::npos) << xml;
    EXPECT_NE(xml.find("<f>销售表[[#This Row],[数量]]*销售表[[#This Row],[单价]]*2</f>"), std::string::npos);
    EXPECT_EQ(cell(edited.bytes, "销售", "J1").rfind("=XLOOKUP(", 0), 0u);
}

// 场景:改格式。期望:只追加新的格式组合,已有的一条不动;值不变,公式不重算;整列只改到有内容的行。
TEST(DocumentsSheetEdit, FormatsCells) {
    const auto edited = edit_sheet(xlsx(), {{{"action", "format"}, {"sheet", "销售"}, {"range", "C:C"}, {"number_format", "0.00\"元\""}, {"bold", true}},
                                            {{"action", "format"}, {"sheet", "销售"}, {"range", "A8:B9"}, {"fill", "#FFF2CC"}, {"color", "#C00000"}, {"align", "center"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(changed_parts(xlsx(), edited.bytes), (std::set<std::string>{"xl/styles.xml", "xl/worksheets/sheet1.xml"}));
    EXPECT_EQ(cell(edited.bytes, "销售", "B8"), "=SUM(B2:B5) → 45");
    EXPECT_NE(describe(edited.bytes, "销售").find("0.00\"元\""), std::string::npos);
    const auto before = part_of(xlsx(), "xl/styles.xml");
    const auto after = part_of(edited.bytes, "xl/styles.xml");
    const auto old_formats = before.substr(before.find("<xf ", before.find("<cellXfs")), 200);
    EXPECT_NE(after.find(old_formats), std::string::npos);
    EXPECT_EQ(part_of(edited.bytes, "xl/worksheets/sheet1.xml").find("<row r=\"13\""), std::string::npos);
    EXPECT_NE(error_of(xlsx(), {{"action", "format"}, {"sheet", "销售"}, {"range", "A1"}, {"number_format", "\"没收尾"}}).find("edit 1"), std::string::npos);
}

// 场景:往空的行、已有行的中间、已有行的前面插新格子,列和行带着默认格式。
// 期望:行列都按顺序;新格子沿用行(优先)或列的格式。
TEST(DocumentsSheetEdit, InsertsCellsInOrder) {
    const std::string styles = "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><fonts count=\"1\"><font/></fonts><fills count=\"1\"><fill/></fills>"
        "<borders count=\"1\"><border/></borders><cellStyleXfs count=\"1\"><xf/></cellStyleXfs><cellXfs count=\"3\"><xf/><xf numFmtId=\"9\"/><xf numFmtId=\"10\"/></cellXfs></styleSheet>";
    auto source = simple_workbook({{"表", "<row r=\"2\" spans=\"2:4\" s=\"2\" customFormat=\"1\"><c r=\"B2\"><v>1</v></c><c r=\"D2\"><v>3</v></c></row><row r=\"5\"><c r=\"A5\"><v>9</v></c></row>", ""}}, "", "", styles);
    source = with_part_change(source, "xl/worksheets/sheet1.xml", "<sheetData>", "<cols><col min=\"3\" max=\"3\" width=\"9\" style=\"1\"/></cols><sheetData>");
    const auto edited = edit_sheet(source, {{{"action", "set_cells"}, {"cell", "C1"}, {"values", {{0.5}, {2}, {0.25}}}}, {{"action", "set_cells"}, {"cell", "E5"}, {"values", 7}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto xml = part_of(edited.bytes, "xl/worksheets/sheet1.xml");
    EXPECT_NE(xml.find("<sheetData><row r=\"1\"><c r=\"C1\" s=\"1\"><v>0.5</v></c></row><row r=\"2\" s=\"2\" customFormat=\"1\"><c r=\"B2\"><v>1</v></c>"
                       "<c r=\"C2\" s=\"2\"><v>2</v></c><c r=\"D2\"><v>3</v></c></row><row r=\"3\"><c r=\"C3\" s=\"1\"><v>0.25</v></c></row>"
                       "<row r=\"5\"><c r=\"A5\"><v>9</v></c><c r=\"E5\"><v>7</v></c></row></sheetData>"), std::string::npos) << xml;
}

// 场景:文件里的行和单元格没写地址(有的导出程序靠先后顺序数)。期望:改动之后别的格子还在原来的位置。
TEST(DocumentsSheetEdit, AddressesImplicitCells) {
    const auto source = simple_workbook({{"表", "<row><c><v>1</v></c><c><v>2</v></c></row><row><c><v>3</v></c></row>", ""}});
    const auto edited = edit_sheet(source, {{{"action", "set_cells"}, {"cell", "B2"}, {"values", 4}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(cell(edited.bytes, "表", "A1:B1"), "1 | B1: 2");
    EXPECT_EQ(cell(edited.bytes, "表", "A2:B2"), "3 | B2: 4");
}

// 场景:页面里人打的字。期望:照 Excel 的习惯认类型;「文本」格式的格子里打什么就是什么。
TEST(DocumentsSheetEdit, UnderstandsTypedValues) {
    const auto source = simple_workbook({{"表", "<row r=\"1\"><c r=\"A1\"><v>1</v></c></row>", ""}});
    json edit{{"action", "set_cells"}, {"cell", "A1"}, {"typed", true}, {"values", {{"1,234.5", "15%", "2026/12/22", "true", "'007", "=1+1", "普通文字", "3-4"}}}};
    const auto edited = edit_sheet(source, json::array({edit}));
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(cell(edited.bytes, "表", "A1:G1"), "1234.5 | B1: 0.15 | C1: 2026-12-22 | D1: TRUE | E1: '007 | F1: =1+1 → 2 | G1: 普通文字");
}

// 场景:改列宽和行高,落在原来写着一片列宽的中间、没写过行高的行、文件里还没有的行;文件里有的行没写行号。
// 期望:只换动到的那几列和那几行,原来的格式、隐藏照旧;行号补齐;单元格不动。
TEST(DocumentsSheetEdit, ResizesColumnsAndRows) {
    auto source = simple_workbook({{"表", "<row ht=\"20\" customHeight=\"1\" x=\"y\"><c><v>1</v></c></row><row s=\"0\"/><row r=\"5\"><c r=\"A5\"><v>9</v></c></row>", ""}});
    source = with_part_change(source, "xl/worksheets/sheet1.xml", "<sheetData>", "<cols><col min=\"2\" max=\"6\" width=\"9\" style=\"0\" bestFit=\"1\" customWidth=\"1\"/></cols><sheetData>");
    const auto edited = edit_sheet(source, {{{"action", "resize"}, {"range", "C:D"}, {"width", 14.28515625}}, {{"action", "resize"}, {"range", "H:H"}, {"width", 3}},
                                            {{"action", "resize"}, {"range", "A1:B4"}, {"height", 30.75}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(edited.result.done.front(), "表!C:D: column width 14.28515625");
    const auto xml = part_of(edited.bytes, "xl/worksheets/sheet1.xml");
    EXPECT_NE(xml.find("<cols><col min=\"2\" max=\"2\" width=\"9\" style=\"0\" bestFit=\"1\" customWidth=\"1\"/>"
                       "<col min=\"3\" max=\"4\" style=\"0\" width=\"14.28515625\" customWidth=\"1\"/>"
                       "<col min=\"5\" max=\"6\" width=\"9\" style=\"0\" bestFit=\"1\" customWidth=\"1\"/>"
                       "<col min=\"8\" max=\"8\" width=\"3\" customWidth=\"1\"/></cols>"), std::string::npos) << xml;
    EXPECT_NE(xml.find("<sheetData><row r=\"1\" x=\"y\" ht=\"30.75\" customHeight=\"1\"><c><v>1</v></c></row><row r=\"2\" s=\"0\" ht=\"30.75\" customHeight=\"1\"/>"
                       "<row r=\"3\" ht=\"30.75\" customHeight=\"1\"/><row r=\"4\" ht=\"30.75\" customHeight=\"1\"/><row r=\"5\"><c r=\"A5\"><v>9</v></c></row></sheetData>"),
              std::string::npos) << xml;
}

// 场景:没有列宽、没有任何行的空表;一次又填内容又改行高;宽度不像话、两个都给、受保护的表。
// 期望:补出该有的元素;内容和行高都在;不行的说清原因。
TEST(DocumentsSheetEdit, ResizesAnEmptySheetAndRefusesNonsense) {
    const auto empty = simple_workbook({{"表", "", ""}});
    const auto edited = edit_sheet(empty, {{{"action", "resize"}, {"range", "A1"}, {"width", 20}}, {{"action", "resize"}, {"range", "2:2"}, {"height", 33}},
                                           {{"action", "set_cells"}, {"cell", "A2"}, {"values", 7}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto xml = part_of(edited.bytes, "xl/worksheets/sheet1.xml");
    EXPECT_NE(xml.find("<cols><col min=\"1\" max=\"1\" width=\"20\" customWidth=\"1\"/></cols><sheetData><row r=\"2\" ht=\"33\" customHeight=\"1\"><c r=\"A2\"><v>7</v></c></row></sheetData>"),
              std::string::npos) << xml;
    const auto bare = with_part_change(empty, "xl/worksheets/sheet1.xml", "<sheetData></sheetData>", "<sheetData/>");
    EXPECT_NE(part_of(edit_sheet(bare, {{"action", "resize"}, {"range", "1:1"}, {"height", 33}}).bytes, "xl/worksheets/sheet1.xml").find("<sheetData><row r=\"1\" ht=\"33\" customHeight=\"1\"/></sheetData>"),
              std::string::npos);
    const auto refused = [&](const std::string& bytes, const json& edit) { return edit_sheet(bytes, edit).result.error; };
    EXPECT_NE(refused(empty, {{"action", "resize"}, {"range", "A:A"}, {"width", 300}}).find("at most 255 characters"), std::string::npos);
    EXPECT_NE(refused(empty, {{"action", "resize"}, {"range", "A:A"}}).find("either width or height"), std::string::npos);
    const auto locked = simple_workbook({{"表", "", "<sheetProtection sheet=\"1\"/>"}});
    EXPECT_NE(refused(locked, {{"action", "resize"}, {"range", "A:A"}, {"width", 9}}).find("is protected"), std::string::npos);
}

// 场景:样例之外的真实工作簿,由环境变量 ACE_DOCUMENTS_SAMPLES 指定目录,平时跳过。
// 期望:每份都能读;在每张表里改一个数字、写一条公式、改一处格式、改列宽和行高之后没有新问题。
TEST(DocumentsSheetSamples, EditsEveryWorkbookInAFolder) {
    const char* folder = std::getenv("ACE_DOCUMENTS_SAMPLES");
    if (!folder) GTEST_SKIP() << "set ACE_DOCUMENTS_SAMPLES to a folder of .xlsx files";
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        const auto extension = entry.path().extension();
        if (extension != ".xlsx" && extension != ".xlsm") continue;
        SCOPED_TRACE(entry.path().filename().u8string());
        const auto source = read_bytes(entry.path());
        const auto package = open_workbook(source, nullptr);
        std::string problem;
        const auto workbook = package ? Workbook::load(*package, &problem) : nullptr;
        if (!workbook) continue;
        std::string bytes = source;
        int done = 0;
        for (std::size_t i = 0; i < workbook->sheets().size(); ++i) {
            const auto* sheet = workbook->sheet(static_cast<int>(i));
            if (!sheet) continue;
            const auto& name = workbook->sheets()[i].name;
            const auto used = sheet->used();
            const auto free = cell_name({used ? used->last.row + 2 : 1, used ? used->last.column + 2 : 1});
            std::vector<json> tries{{{"action", "set_cells"}, {"sheet", name}, {"cell", free}, {"values", {{"=1+1", "2026-12-22", "文字"}}}},
                                    {{"action", "format"}, {"sheet", name}, {"range", free}, {"bold", true}, {"fill", "#FFFF00"}},
                                    {{"action", "resize"}, {"sheet", name}, {"range", "B:C"}, {"width", 18.5}},
                                    {{"action", "resize"}, {"sheet", name}, {"range", "2:" + std::to_string(used ? used->last.row + 5 : 5)}, {"height", 30}}};
            int numbers = 0;
            for (const auto& item : sheet->cells()) {
                if (item.type == SheetCell::Type::Number && item.value_end && ++numbers <= 3) {
                    tries.push_back({{"action", "set_cells"}, {"sheet", name}, {"cell", cell_name(item.at)}, {"values", 12345}});
                }
            }
            for (const auto& one : tries) {
                std::string error;
                DocumentEditResult result;
                auto next = apply_document_edits(DocumentKind::Sheet, bytes, json::array({one}), result, error);
                if (!next) { // 合并区域、保护这类拒绝是正常的
                    problem = result.error;
                    continue;
                }
                auto checked = check_for_save(std::move(*next), bytes);
                EXPECT_TRUE(checked.problems.empty()) << one << " " << checked.problems.front();
                if (checked.bytes.empty()) continue;
                bytes = std::move(checked.bytes);
                ++done;
            }
        }
        if (problem.find(" is protected;") == std::string::npos) EXPECT_GT(done, 0) << problem;
        if (const char* out = std::getenv("ACE_DOCUMENTS_OUT"); out && done) {
            const auto name = "sample-" + entry.path().filename().string();
            std::ofstream(std::filesystem::path(out) / name, std::ios::binary) << bytes;
            std::ofstream(std::filesystem::path(out) / (name + ".json"), std::ios::binary) << contents(DocumentKind::Sheet, bytes).dump();
        }
    }
}

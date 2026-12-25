// 覆盖对话里改 PPT 的指令(src/adapters/slides/deck_*.cpp)。样例文件的内容见 pptx_check_test.cpp 开头。
// 设了环境变量 ACE_SLIDES_OUT(目录)时,每个用例把存出的文件留在那里,拿去用真 PowerPoint 打开。
#include "slides/deck_edit.hpp"
#include "slides/deck_model.hpp"
#include "ooxml/package_parts.hpp"
#include "slides/pptx_check.hpp"
#include "test_support/slides_fixture.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>

using namespace acecode::slides;
using namespace acecode_test::slides;
using nlohmann::json;

// 场景:读整份文件。期望:每个对象有编号、种类、像素位置;占位符没写位置时用版式的;表格、图表、SmartArt、备注的
// 文字都读得到 —— 模型靠这份说明决定改哪里。
TEST(SlidesDeckRead, ListsShapesTextTablesChartsAndNotes) {
    const auto package = PptxPackage::open(fixture());
    const auto text = describe_deck(*package, {}, 1 << 20);
    EXPECT_EQ(text.rfind("6 slides, 1280 x 720 px\n", 0), 0u) << text.substr(0, 80);
    EXPECT_NE(text.find("- shape 2 \"标题 1\" text (ctrTitle placeholder) [160, 118, 960, 251]\n    | 2026 年第四季度经营回顾\n"),
              std::string::npos) << text;
    EXPECT_NE(text.find("notes:\n    | 备注:开场白,先讲结论。"), std::string::npos);
    EXPECT_NE(text.find("| 步骤 5"), std::string::npos);
    EXPECT_NE(text.find("| row 1: "), std::string::npos);
    EXPECT_NE(text.find("| categories: "), std::string::npos);
    EXPECT_NE(text.find("| series "), std::string::npos);
    EXPECT_NE(text.find("section \""), std::string::npos);
    // 第二级大纲用一个制表符表示。
    EXPECT_NE(text.find("    | \t瓶颈从实施"), std::string::npos);
}

// 场景:文件很长,说明超过上限。期望:停在页面边界,并说清哪几页没写出来,不会悄悄少一截。
TEST(SlidesDeckRead, SaysWhichSlidesAreMissingWhenTheOutputIsLong) {
    const auto package = PptxPackage::open(fixture());
    const auto text = describe_deck(*package, {1, 2, 4}, 10);
    EXPECT_NE(text.find("Slide 2"), std::string::npos);
    EXPECT_EQ(text.find("\nSlide 3"), std::string::npos);
    EXPECT_NE(text.find("Not shown: slides 3,5."), std::string::npos);
}

// 场景:正文四段(第四段是二级),在第二段后面插一段、改第一段里的一个数字。
// 期望:没动的段落逐字节不变;第一段里粗体和橙色的那几截格式都还在;新段落沿用前一段的级别。
TEST(SlidesDeckText, RewritingKeepsFormattingOfUntouchedText) {
    const auto before = PptxPackage::open(fixture());
    const auto old = slide(*before, 2);
    const auto& body = old.shapes.at(1);
    ASSERT_EQ(body.placeholder, "body");
    const auto paragraphs = old.doc.children(body.text_body, "p");
    ASSERT_EQ(paragraphs.size(), 4u);
    const auto raw = [](const SlideModel& model, int node) {
        return model.doc.text().substr(model.doc.node(node).begin, model.doc.node(node).end - model.doc.node(node).begin);
    };
    const auto listing = describe_slide(*before, 1);
    std::string text;
    for (std::size_t at = listing.find("    | ", listing.find("shape " + std::to_string(body.id))); at != std::string::npos;) {
        const auto stop = listing.find('\n', at);
        text += (text.empty() ? "" : "\n") + listing.substr(at + 6, stop - at - 6);
        at = listing.compare(stop + 1, 6, "    | ") == 0 ? stop + 1 : std::string::npos;
    }
    const auto number = text.find("45");
    ASSERT_NE(number, std::string::npos) << text;
    text.replace(number, 2, "60");
    const auto second = text.find('\n', text.find('\n') + 1);
    text.insert(second, "\n新加的一段");

    const auto edited = edit({{{"action", "set_text"}, {"slide", 2}, {"shape", body.id}, {"text", text}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto now = slide(*edited.package, 2);
    const auto after = now.doc.children(now.shapes.at(1).text_body, "p");
    ASSERT_EQ(after.size(), 5u);
    EXPECT_EQ(raw(now, after[1]), raw(old, paragraphs[1]));
    EXPECT_EQ(raw(now, after[3]), raw(old, paragraphs[2]));
    EXPECT_EQ(raw(now, after[4]), raw(old, paragraphs[3]));
    EXPECT_NE(raw(now, after[2]).find("新加的一段"), std::string::npos);
    EXPECT_EQ(raw(now, after[2]).find("lvl="), std::string::npos);
    auto expected = raw(old, paragraphs[0]);
    expected.replace(expected.find("45"), 2, "60");
    EXPECT_EQ(raw(now, after[0]), expected);
}

// 场景:要替换的文字横跨两截不同语言的文字(PowerPoint 会把「2026 」和「年第四季度」分成两截)。
// 期望:照样找得到;换上去的字用第一截的格式;找不到时报错、不存盘。
TEST(SlidesDeckText, ReplacesAcrossRunsAndReportsMissingText) {
    const auto edited = edit({{{"action", "replace_text"}, {"find", "2026 年第四季度"}, {"replace", "2027 年<一季度>"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(edited.result.done.front(), "replaced 1 occurrence on slide 1");
    EXPECT_NE(describe_slide(*edited.package, 0).find("| 2027 年<一季度>经营回顾"), std::string::npos);

    const auto missing = edit({{{"action", "replace_text"}, {"find", "不存在的文字"}, {"replace", "x"}}});
    EXPECT_FALSE(missing.result.ok);
    EXPECT_NE(missing.result.error.find("edit 1: \"不存在的文字\" was not found"), std::string::npos);
}

// 场景:只给段落里的几个字加粗换色,再把整个标题居中、换字号。
// 期望:那几个字单独成一截带上新格式,子元素顺序符合规范(颜色在字体前面),其余文字内容不变。
TEST(SlidesDeckText, FormatsOnlyTheMatchedText) {
    const auto before = describe_slide(*PptxPackage::open(fixture()), 1);
    const auto edited = edit({
        {{"action", "format"}, {"slide", 2}, {"shape", 2}, {"match", "三件事"}, {"bold", true}, {"color", "#c00000"}, {"font", "黑体"}},
        {{"action", "format"}, {"slide", 2}, {"shape", 2}, {"align", "center"}, {"size", 36}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto xml = *edited.package->read(edited.package->slides()[1]);
    const auto at = xml.find("<a:t>三件事</a:t>");
    ASSERT_NE(at, std::string::npos);
    const auto start = xml.rfind("<a:rPr", at);
    const auto style = xml.substr(start, at - start);
    EXPECT_NE(style.find("b=\"1\""), std::string::npos);
    EXPECT_NE(style.find("sz=\"3600\""), std::string::npos);
    EXPECT_LT(style.find("<a:srgbClr val=\"C00000\"/>"), style.find("<a:latin typeface=\"黑体\"/><a:ea typeface=\"黑体\"/>"));
    EXPECT_NE(xml.find("algn=\"ctr\""), std::string::npos);
    EXPECT_EQ(describe_slide(*edited.package, 1), before);
}

// 场景:改表格的一格、给整张表换字号;再试没有的格子。期望:只有那一格的文字变了;没有的格子报错。
TEST(SlidesDeckText, EditsOneTableCell) {
    const auto package = PptxPackage::open(fixture());
    const auto model = slide(*package, 5);
    const auto table = std::find_if(model.shapes.begin(), model.shapes.end(), [](const ShapeInfo& s) { return s.kind == "table"; });
    ASSERT_NE(table, model.shapes.end());
    const auto edited = edit({
        {{"action", "set_text"}, {"slide", 5}, {"shape", table->id}, {"row", 2}, {"column", 1}, {"text", "华南区"}},
        {{"action", "format"}, {"slide", 5}, {"shape", table->id}, {"size", 14}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_NE(describe_slide(*edited.package, 4).find("| row 2: 华南区 | "), std::string::npos);

    const auto outside = edit({{{"action", "set_text"}, {"slide", 5}, {"shape", table->id}, {"row", 99}, {"column", 1}, {"text", "x"}}});
    EXPECT_NE(outside.result.error.find("has no such cell"), std::string::npos);
    const auto whole = edit({{{"action", "set_text"}, {"slide", 5}, {"shape", table->id}, {"text", "x"}}});
    EXPECT_NE(whole.result.error.find("give row and column"), std::string::npos);
}

// 场景:图表、SmartArt 的文字 —— 改不稳的都不做。期望:报清楚原因。
TEST(SlidesDeckEdit, RefusesWhatItCannotDoSafely) {
    const auto package = PptxPackage::open(fixture());
    const auto first = [&package](std::size_t number, const std::string& kind) {
        for (const auto& shape : slide(*package, number).shapes) if (shape.kind == kind) return shape.id;
        return -1;
    };
    EXPECT_NE(edit({{{"action", "set_text"}, {"slide", 3}, {"shape", first(3, "smartart")}, {"text", "x"}}})
        .result.error.find("is a smartart"), std::string::npos);
    EXPECT_NE(edit({{{"action", "set_text"}, {"slide", 6}, {"shape", first(6, "chart")}, {"text", "x"}}})
        .result.error.find("is a chart"), std::string::npos);
    const auto unknown = edit({{{"action", "set_text"}, {"slide", 1}, {"shape", 77}, {"text", "x"}}});
    EXPECT_EQ(unknown.result.error, "edit 1: slide 1 has no shape 77; it has 2, 3");
    EXPECT_NE(edit({{{"action", "explode"}}}).result.error.find("unknown action"), std::string::npos);
    EXPECT_FALSE(edit(json::array()).result.ok);
    EXPECT_NE(edit({{{"action", "format"}, {"slide", 1}, {"shape", 2}, {"color", "red"}}})
        .result.error.find("must look like"), std::string::npos);
}

// 场景:移动一个位置来自版式的标题占位符,和一个自己有位置的组合。
// 期望:标题得到自己的位置,宽高沿用版式的;组合里的成员跟着一起动。
TEST(SlidesDeckEdit, MovesPlaceholdersAndGroups) {
    const auto package = PptxPackage::open(fixture());
    const auto model = slide(*package, 4);
    const auto group = std::find_if(model.shapes.begin(), model.shapes.end(), [](const ShapeInfo& s) { return s.kind == "group"; });
    ASSERT_NE(group, model.shapes.end());
    const auto member = *(group + 1);
    ASSERT_EQ(member.depth, 1);
    const auto target = group->rect->x / kEmuPerPixel + 40;
    const auto edited = edit({{{"action", "set_position"}, {"slide", 1}, {"shape", 2}, {"x", 100}, {"y", 50}},
                              {{"action", "set_position"}, {"slide", 4}, {"shape", group->id}, {"x", target}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_NE(describe_slide(*edited.package, 0).find("[100, 50, 960, 251]"), std::string::npos);
    const auto now = slide(*edited.package, 4);
    EXPECT_NEAR(now.find(member.id)->rect->x - member.rect->x, 40 * kEmuPerPixel, 2);
}

// 场景:加文本框、带填充的形状和图片,图片只给宽度。期望:编号接着往后排、互不重复;图片按原比例算高;
// 内容类型和关系都登记好(由 edit() 里的检查保证)。
TEST(SlidesDeckEdit, AddsTextBoxesShapesAndPictures) {
    const auto edited = edit({
        {{"action", "add_shape"}, {"slide", 1}, {"x", 40}, {"y", 600}, {"width", 400}, {"height", 60},
         {"text", "第一行\n\t第二级"}, {"size", 20}, {"color", "#1F4E79"}},
        {{"action", "add_shape"}, {"slide", 1}, {"geometry", "roundRect"}, {"x", 500}, {"y", 600}, {"width", 200}, {"height", 60},
         {"text", "按钮 & <标签>"}, {"fill", "#16a34a"}, {"outline", "#000000"}, {"outline_width", 2}},
        {{"action", "add_picture"}, {"slide", 1}, {"image", "logo.png"}, {"x", 800}, {"y", 600}, {"width", 100}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(edited.result.done[2], "slide 1: added picture, shape 6");
    const auto text = describe_slide(*edited.package, 0);
    EXPECT_NE(text.find("- shape 4 \"TextBox 3\" text [40, 600, 400, 60]\n    | 第一行\n    | \t第二级\n"), std::string::npos) << text;
    EXPECT_NE(text.find("- shape 5 \"Shape 4\" shape [500, 600, 200, 60]\n    | 按钮 & <标签>\n"), std::string::npos) << text;
    EXPECT_NE(text.find("- shape 6 \"Picture 5\" picture [800, 600, 100, 50]"), std::string::npos) << text;
    EXPECT_NE(edit({{{"action", "add_picture"}, {"slide", 1}, {"image", "none.png"}, {"x", 0}, {"y", 0}}})
        .result.error.find("picture not found"), std::string::npos);
}

// 场景:删掉带动画的标题,和只有一页用到的图表。期望:那一步动画跟着没了;图表、内嵌 Excel 不留在包里。
TEST(SlidesDeckEdit, DeletingShapesCleansUpWhatOnlyTheyUsed) {
    const auto package = PptxPackage::open(fixture());
    int chart = -1;
    for (const auto& shape : slide(*package, 6).shapes) if (shape.kind == "chart") chart = shape.id;
    ASSERT_TRUE(package->has("ppt/charts/chart1.xml"));
    const auto edited = edit({{{"action", "delete_shape"}, {"slide", 1}, {"shape", 2}},
                              {{"action", "delete_shape"}, {"slide", 6}, {"shape", chart}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_FALSE(edited.package->has("ppt/charts/chart1.xml"));
    EXPECT_FALSE(edited.package->has("ppt/embeddings/Microsoft_Excel_Worksheet.xlsx"));
    EXPECT_EQ(edited.package->read(edited.package->slides()[0])->find("spid=\"2\""), std::string::npos);
}

// 场景:复制带图表的页和带备注的页。期望:副本紧跟原页、在同一节;图表和备注各有自己的一份;
// 改副本不影响原页。
TEST(SlidesDeckPages, DuplicatesWithOwnChartAndNotes) {
    const auto edited = edit({{{"action", "duplicate_slide"}, {"slide", 6}}, {{"action", "duplicate_slide"}, {"slide", 1}},
                              {{"action", "set_notes"}, {"slide", 2}, {"text", "副本的备注"}},
                              {{"action", "replace_text"}, {"slide", 2}, {"find", "回顾"}, {"replace", "展望"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto& package = *edited.package;
    ASSERT_EQ(package.slides().size(), 8u);
    EXPECT_EQ(edited.result.added.size(), 2u);
    EXPECT_NE(describe_slide(package, 0).find("经营回顾"), std::string::npos);
    EXPECT_NE(describe_slide(package, 1).find("经营展望"), std::string::npos);
    EXPECT_NE(notes_text(package, package.slides()[0]).find("开场白"), std::string::npos);
    EXPECT_EQ(notes_text(package, package.slides()[1]), "副本的备注");
    EXPECT_NE(related_part(package, package.slides()[6], "/chart"), related_part(package, package.slides()[7], "/chart"));
    // 两页都在分节列表里,一页只出现一次。
    const auto main = *package.read("ppt/presentation.xml");
    EXPECT_EQ(count(main, "<p14:sldId "), 8);
}

// 场景:新建一页,指定版式并填两个占位符;再试不存在的版式。
// 期望:新页在指定位置,文字进了标题和正文;不存在的版式报错并列出可用的。
TEST(SlidesDeckPages, AddsSlideFromLayout) {
    const auto names = layouts(*PptxPackage::open(fixture()));
    ASSERT_GT(names.size(), 1u);
    const auto edited = edit({{{"action", "add_slide"}, {"slide", 2}, {"layout", names[1].name},
                               {"texts", {"新的一页", "第一点\n\t细节\n第二点"}}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(edited.result.done.front(), "added slide 3");
    ASSERT_EQ(edited.package->slides().size(), 7u);
    const auto text = describe_slide(*edited.package, 2);
    EXPECT_NE(text.find("| 新的一页\n"), std::string::npos) << text;
    EXPECT_NE(text.find("    | 第一点\n    | \t细节\n    | 第二点\n"), std::string::npos) << text;
    // 没说用哪个版式:封面后面用排在后面的版式,普通页后面沿用它的。
    const auto followed = edit({{{"action", "add_slide"}, {"slide", 6}}, {{"action", "add_slide"}, {"slide", 1}}});
    ASSERT_TRUE(followed.result.ok) << followed.result.error;
    const auto layout_of = [&followed](std::size_t index) {
        return related_part(*followed.package, followed.package->slides()[index], "/slideLayout");
    };
    EXPECT_EQ(layout_of(1), names[1].part);
    EXPECT_EQ(layout_of(7), layout_of(6));
    const auto wrong = edit({{{"action", "add_slide"}, {"slide", 1}, {"layout", "没有这个"}}});
    EXPECT_NE(wrong.result.error.find("available: \""), std::string::npos);
}

// 场景:模型一批指令里先在最后加一页、往新页上放文本框,再删掉第 2 页。
// 期望:回给模型的新页说明用最终的页码(第 6 页),内容也是全部做完之后的,包括后加的文本框。
// 回归:以前在加页那一刻就写好说明,模型看到「Slide 7」而文件只有 6 页,也看不到后加的东西。
TEST(SlidesDeckPages, ReportsAddedSlidesAtTheirFinalNumbers) {
    const auto edited = edit({{{"action", "add_slide"}, {"slide", 6}, {"texts", {"下一步计划"}}},
                              {{"action", "add_shape"}, {"slide", 7}, {"x", 40}, {"y", 600}, {"width", 300}, {"height", 60}, {"text", "后加的说明"}},
                              {{"action", "delete_slide"}, {"slide", 2}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(edited.result.done.front(), "added slide 7");
    ASSERT_EQ(edited.result.added.size(), 1u);
    const auto& page = edited.result.added.front();
    EXPECT_EQ(page.rfind("Slide 6 ", 0), 0u) << page;
    EXPECT_NE(page.find("下一步计划"), std::string::npos) << page;
    EXPECT_NE(page.find("后加的说明"), std::string::npos) << page;
    // 加了又删掉的页不再报告。
    const auto removed = edit({{{"action", "add_slide"}, {"slide", 1}}, {{"action", "delete_slide"}, {"slide", 2}}});
    ASSERT_TRUE(removed.result.ok) << removed.result.error;
    EXPECT_TRUE(removed.result.added.empty());
}

// 场景:删掉中间带 SmartArt 的页,再把最后一页移到最前。期望:SmartArt 的五个部件都不留;分节列表跟着变;
// 删到只剩一页时拒绝。
TEST(SlidesDeckPages, DeletesAndMoves) {
    const auto last = describe_slide(*PptxPackage::open(fixture()), 5);
    const auto edited = edit({{{"action", "delete_slide"}, {"slide", 3}}, {{"action", "move_slide"}, {"slide", 5}, {"to", 1}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto& package = *edited.package;
    ASSERT_EQ(package.slides().size(), 5u);
    for (const auto& part : package.parts()) EXPECT_EQ(part.find("diagrams"), std::string::npos) << part;
    EXPECT_NE(describe_slide(package, 0).find(last.substr(last.find("- shape"), 40)), std::string::npos);
    EXPECT_EQ(count(*package.read("ppt/presentation.xml"), "<p14:sldId "), 5);

    json all = json::array();
    for (int i = 0; i < 6; ++i) all.push_back({{"action", "delete_slide"}, {"slide", 1}});
    EXPECT_NE(edit(all).result.error.find("edit 6: the last slide cannot be deleted"), std::string::npos);
}

// 场景:隐藏第 2 页;再取消;对本来就没隐藏的页取消。
// 期望:隐藏只在这一页写 show="0",别的部件不动;取消之后标记没了;没隐藏的那页一个字节都不变。
TEST(SlidesDeckPages, HidesAndShowsSlides) {
    const auto before = PptxPackage::open(fixture());
    const auto hidden = edit(json::array({{{"action", "set_hidden"}, {"slide", 2}, {"hidden", true}}}));
    ASSERT_TRUE(hidden.result.ok) << hidden.result.error;
    for (const auto& part : before->parts()) {
        if (part != before->slides()[1]) EXPECT_EQ(hidden.package->read(part), before->read(part)) << part;
    }
    EXPECT_EQ(slide(*hidden.package, 2).doc.node(0).value("show"), "0");
    EXPECT_NE(describe_deck(*hidden.package, {}, 1 << 20).find("hidden"), std::string::npos);

    const auto shown = edit(*hidden.package->save(), json::array({
        {{"action", "set_hidden"}, {"slide", 2}, {"hidden", false}}, {{"action", "set_hidden"}, {"slide", 1}, {"hidden", false}}}));
    ASSERT_TRUE(shown.result.ok) << shown.result.error;
    EXPECT_EQ(slide(*shown.package, 2).doc.node(0).attribute("show"), nullptr);
    EXPECT_EQ(slide(*shown.package, 1).doc.text(), slide(*before, 1).doc.text());
}

// 场景:别的页有链接跳到被删的页。期望:链接一起去掉,文字留着 —— 留下断掉的链接 PowerPoint 会要求修复。
TEST(SlidesDeckPages, DeletingSlideDropsLinksToIt) {
    auto package = PptxPackage::open(fixture());
    const auto from = package->slides()[1];
    const auto id = add_relationship(*package, from, "http://schemas.openxmlformats.org/officeDocument/2006/relationships/slide",
                                     package->slides()[4]);
    auto xml = *package->read(from);
    const auto at = xml.find("<a:t>三件事");
    ASSERT_NE(at, std::string::npos);
    const auto style = xml.rfind("<a:rPr", at);
    const auto close = xml.find("/>", style);
    ASSERT_LT(close, at);
    xml.replace(close, 2, "><a:hlinkClick r:id=\"" + id + "\" action=\"ppaction://hlinksldjump\"/></a:rPr>");
    package->write(from, xml);
    const auto source = *package->save();
    const auto edited = edit(source, {{{"action", "delete_slide"}, {"slide", 5}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto now = *edited.package->read(from);
    EXPECT_EQ(now.find("hlinksldjump"), std::string::npos);
    EXPECT_NE(now.find("三件事"), std::string::npos);
}

// 场景:文件没有备注母版(不是 PowerPoint 生成的文件常见),给一页写备注。
// 期望:母版、主题、备注页都补齐并登记;第二页再写时共用同一个母版。
TEST(SlidesDeckPages, WritesNotesWithoutNotesMaster) {
    auto package = PptxPackage::open(fixture());
    const auto main = package->presentation_part();
    const auto first = package->slides()[0];
    for (const auto& link : package->relationships(first)) {
        if (link.target.find("notesSlide") != std::string::npos) remove_relationships(*package, first, {link.id});
    }
    for (const auto& link : package->relationships(main)) {
        if (link.target.find("notesMaster") != std::string::npos) remove_relationships(*package, main, {link.id});
    }
    auto xml = *package->read(main);
    const auto start = xml.find("<p:notesMasterIdLst>");
    xml.erase(start, xml.find("</p:notesMasterIdLst>") + 21 - start);
    package->write(main, xml);
    for (const auto* part : {"ppt/notesSlides/notesSlide1.xml", "ppt/notesMasters/notesMaster1.xml", "ppt/theme/theme2.xml"}) {
        remove_part(*package, part);
    }
    ASSERT_TRUE(package_problems(*package).empty());
    const auto edited = edit(*package->save(), {{{"action", "set_notes"}, {"slide", 1}, {"text", "先讲结论\n再讲数据"}},
                                                {{"action", "set_notes"}, {"slide", 2}, {"text", "第二页"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto& now = *edited.package;
    EXPECT_EQ(notes_text(now, now.slides()[0]), "先讲结论\n再讲数据");
    EXPECT_EQ(notes_text(now, now.slides()[1]), "第二页");
    EXPECT_TRUE(now.has("ppt/notesMasters/notesMaster1.xml"));
    EXPECT_FALSE(now.has("ppt/notesMasters/notesMaster2.xml"));
}

// 场景:Open XML SDK 生成的文件把命名空间声明写在每个小元素上,页面开头没有;空段落是自闭合的 <a:p/>。
// 期望:往里加位置、填充、文字、备注后,新元素都带着声明。
// 回归:2026-12-11 拿 70 多份别的软件生成的 PPT 批量试,4 份改完 PowerPoint 打不开,都是缺声明。
TEST(SlidesDeckEdit, WorksWhenNamespacesAreDeclaredOnEachElement) {
    auto package = PptxPackage::open(fixture());
    const std::string declaration = " xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\"";
    const auto scatter = [&package, &declaration](const std::string& part) {
        auto xml = *package->read(part);
        xml.erase(xml.find(declaration), declaration.size());
        ASSERT_FALSE(undeclared_prefixes(*XmlDocument::parse(xml)).empty());
        xml = declare_prefixes(std::move(xml));
        ASSERT_GT(count(xml, declaration), 5);
        package->write(part, std::move(xml));
    };
    const auto first = package->slides()[0];
    scatter(first);
    scatter(related_part(*package, first, "/notesSlide"));
    ASSERT_TRUE(package_problems(*package).empty());
    // 副标题清空成一个自闭合的段落。
    auto xml = *package->read(first);
    const auto begin = xml.find("<a:p" + declaration, xml.find("type=\"subTitle\""));
    const auto end = xml.find("</p:txBody>", begin);
    ASSERT_NE(begin, std::string::npos);
    xml.replace(begin, end - begin, "<a:p" + declaration + " />");
    package->write(first, xml);
    const auto edited = edit(*package->save(), {
        {{"action", "set_text"}, {"slide", 1}, {"shape", 3}, {"text", "新的副标题\n第二段"}},
        {{"action", "set_position"}, {"slide", 1}, {"shape", 2}, {"x", 10}},
        {{"action", "format"}, {"slide", 1}, {"shape", 3}, {"fill", "#FFFF00"}, {"outline", "#000000"}, {"bold", true}},
        {{"action", "set_notes"}, {"slide", 1}, {"text", "新备注\n第二段"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_NE(describe_slide(*edited.package, 0).find("    | 新的副标题\n    | 第二段\n"), std::string::npos);
}

// 场景:一批指令里后面的不行。期望:整体失败并指出是第几条;调用方据此什么都不存。
TEST(SlidesDeckEdit, OneFailureFailsTheBatch) {
    const auto edited = edit({{{"action", "set_text"}, {"slide", 1}, {"shape", 2}, {"text", "新标题"}},
                              {{"action", "delete_slide"}, {"slide", 60}}});
    EXPECT_FALSE(edited.result.ok);
    EXPECT_EQ(edited.result.error, "edit 2: there is no slide 60; the deck has 6");
}

// 场景:参数说明与实现对不上时模型会用到不存在的指令。期望:说明里列的每种指令实现都认识。
TEST(SlidesDeckEdit, SchemaOnlyOffersKnownActions) {
    const auto schema = deck_edit_schema();
    for (const auto& action : schema["items"]["properties"]["action"]["enum"]) {
        const auto result = edit({{{"action", action}}}).result;
        EXPECT_EQ(result.error.find("unknown action"), std::string::npos) << action;
    }
}

// 场景:样例文件之外的真实 PPT,由环境变量 ACE_SLIDES_DECKS 指定目录,平时跳过。
// 期望:每份都能读;复制首页、加一页、写备注、改第一处文字、移动、删除一轮之后没有新问题。
// 配合 ACE_SLIDES_OUT 把结果拿去用真 PowerPoint 打开。
TEST(SlidesDeckSamples, EditsEveryDeckInAFolder) {
    const char* folder = std::getenv("ACE_SLIDES_DECKS");
    if (!folder) GTEST_SKIP() << "set ACE_SLIDES_DECKS to a folder of .pptx files";
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        if (entry.path().extension() != ".pptx") continue;
        SCOPED_TRACE(entry.path().filename().u8string());
        const auto source = read_bytes(entry.path());
        const auto package = PptxPackage::open(source);
        if (!package || layouts(*package).empty() || related_part(*package, package->presentation_part(), "/slideMaster").empty()) continue; // 加密、损坏,或没有版式(PowerPoint 也打不开)
        const auto count = package->slides().size();
        ASSERT_FALSE(describe_deck(*package, {}, 1 << 24).empty());
        json edits = json::array();
        for (std::size_t index = 0; index < count && edits.empty(); ++index) {
            for (const auto& shape : slide(*package, index + 1).shapes) {
                if (shape.text_body < 0 || shape.alternate) continue;
                edits.push_back({{"action", "set_text"}, {"slide", index + 1}, {"shape", shape.id}, {"text", "改过的文字\n第二段"}});
                edits.push_back({{"action", "format"}, {"slide", index + 1}, {"shape", shape.id}, {"bold", true}, {"color", "#C00000"}});
                break;
            }
        }
        const auto last = count;
        edits.push_back({{"action", "duplicate_slide"}, {"slide", last}});
        edits.push_back({{"action", "add_slide"}, {"slide", 1}});
        edits.push_back({{"action", "set_notes"}, {"slide", 1}, {"text", "备注"}});
        edits.push_back({{"action", "set_notes"}, {"slide", last + 2}, {"text", "副本的备注"}});
        edits.push_back({{"action", "add_shape"}, {"slide", 2}, {"x", 50}, {"y", 50}, {"width", 300}, {"height", 80}, {"text", "新文本框"}});
        edits.push_back({{"action", "add_picture"}, {"slide", 2}, {"image", "logo.png"}, {"x", 400}, {"y", 50}, {"width", 80}});
        edits.push_back({{"action", "move_slide"}, {"slide", last + 2}, {"to", 1}});
        if (count > 2) edits.push_back({{"action", "delete_slide"}, {"slide", 4}});
        auto edited = edit(source, edits);
        // 没有主题的母版 PowerPoint 也打不开,写不了备注属正常。
        if (edited.result.error.find("no slide master") != std::string::npos) continue;
        EXPECT_TRUE(edited.result.ok) << edited.result.error;
        if (!edited.package) continue;
        // 一条条往上加;拒绝的(合并单元格、散点图……)跳过,做了的都要留下好文件。
        json more = json::array();
        for (std::size_t number = 1; number <= edited.package->slides().size(); ++number) {
            const auto model = slide(*edited.package, number);
            for (const auto& shape : model.shapes) {
                if (shape.depth > 0) continue;
                const json at{{"slide", number}, {"shape", shape.id}};
                const auto add = [&more, &at](json item) { item.update(at); more.push_back(std::move(item)); };
                if (shape.kind == "table") {
                    add({{"action", "add_table_row"}, {"texts", {"新", "行"}}});
                    add({{"action", "add_table_column"}, {"texts", {"新", "列"}}});
                }
                if (shape.kind == "chart") {
                    add({{"action", "set_chart_data"}, {"categories", {"a", "b"}}, {"series", {{{"name", "x"}, {"values", {1, 2}}}, {{"name", "y"}, {"values", {3, 4}}}}}});
                }
                if (shape.kind == "picture") add({{"action", "crop_picture"}, {"crop_left", 10}});
                if (shape.kind == "group") add({{"action", "ungroup"}});
                add({{"action", "copy_shape"}, {"to", 1}});
                add({{"action", "set_position"}, {"rotation", 15}});
            }
            if (number >= 4) break;
        }
        more.push_back({{"action", "set_theme"}, {"theme", "warm"}});
        more.push_back({{"action", "set_layout"}, {"slide", 1}, {"layout", layouts(*package).back().name}});
        more.push_back({{"action", "add_table"}, {"slide", 1}, {"x", 10}, {"y", 10}, {"width", 400}, {"rows", json::array({json::array({"a", "b"}), json::array({"1", "2"})})}});
        more.push_back({{"action", "add_chart"}, {"slide", 1}, {"chart", "line"}, {"x", 500}, {"y", 10}, {"width", 400}, {"height", 300},
                        {"categories", {"a", "b"}}, {"series", {{{"name", "x"}, {"values", {1, 2}}}}}});
        int done = 0;
        for (const auto& item : more) {
            auto next = edit(*edited.package->save(), json::array({item}));
            if (!next.result.ok) {
                std::cout << entry.path().filename().string() << ": " << next.result.error << "\n";
                continue;
            }
            edited = std::move(next);
            ++done;
        }
        std::cout << entry.path().filename().string() << ": " << done << " of " << more.size() << "\n";
        if (const char* out = std::getenv("ACE_SLIDES_OUT"); out && edited.package) {
            std::ofstream(std::filesystem::path(out) / entry.path().filename(), std::ios::binary) << *edited.package->save();
        }
    }
}

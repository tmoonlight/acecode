// 覆盖 src/adapters/slides 的包读写、存盘前修补与检查。
// 样例 tests/fixtures/slides/features.pptx 由 PowerPoint 生成,第 1 页有切换和两步动画、第 3 页 SmartArt、
// 第 4 页组合 / 立体 / 链接 / 艺术字、第 5 页表格、第 6 页图表(内嵌 Excel),分两节。
#include "slides/pptx_check.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>

using namespace acecode::slides;

namespace {

std::string fixture() {
    const auto path = std::filesystem::path(__FILE__).parent_path().parent_path() / "fixtures/slides/features.pptx";
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    const auto at = text.find(from);
    EXPECT_NE(at, std::string::npos) << from;
    if (at != std::string::npos) text.replace(at, from.size(), to);
    return text;
}

// 照网页引擎「复制一页」的做法:新页的关系表照抄,图表 / SmartArt 仍指向原来那份。
void duplicate_like_the_engine(PptxPackage& package, const std::string& slide) {
    const std::string copy = "ppt/slides/slide7.xml";
    package.write(copy, *package.read(slide));
    package.write(relationships_part(copy), *package.read(relationships_part(slide)));
    package.write("[Content_Types].xml", replaced(*package.read("[Content_Types].xml"),
        "<Override PartName=\"/ppt/slides/slide1.xml\"",
        "<Override PartName=\"/ppt/slides/slide7.xml\" ContentType=\"application/vnd.openxmlformats-officedocument."
        "presentationml.slide+xml\"/><Override PartName=\"/ppt/slides/slide1.xml\""));
    package.write("ppt/_rels/presentation.xml.rels", replaced(*package.read("ppt/_rels/presentation.xml.rels"),
        "</Relationships>", "<Relationship Id=\"rId907\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/"
        "relationships/slide\" Target=\"slides/slide7.xml\"/></Relationships>"));
    package.write("ppt/presentation.xml", replaced(*package.read("ppt/presentation.xml"),
        "</p:sldIdLst>", "<p:sldId id=\"907\" r:id=\"rId907\"/></p:sldIdLst>"));
}

} // namespace

// 场景:打开后什么都不改就保存。期望:返回打开时的原字节。
TEST(SlidesPackage, UnchangedPackageKeepsItsBytes) {
    const auto bytes = fixture();
    const auto package = PptxPackage::open(bytes);
    ASSERT_TRUE(package);
    EXPECT_EQ(package->slides().size(), 6u);
    EXPECT_EQ(package->save(), bytes);
    EXPECT_TRUE(package_problems(*package).empty());
    EXPECT_FALSE(repair_for_powerpoint(*package));
}

// 场景:只改一页里的一个字。期望:重新打开后其余部件逐字节相同 —— 动画、图表、SmartArt 都不受牵连。
TEST(SlidesPackage, WritingOnePartKeepsEveryOtherPart) {
    const auto before = PptxPackage::open(fixture());
    const auto package = PptxPackage::open(fixture());
    ASSERT_TRUE(before && package);
    package->write("ppt/slides/slide5.xml", replaced(*package->read("ppt/slides/slide5.xml"), "上海", "北京"));
    const auto saved = package->save();
    ASSERT_TRUE(saved);
    const auto after = PptxPackage::open(*saved);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->parts(), before->parts());
    for (const auto& part : before->parts()) {
        if (part == "ppt/slides/slide5.xml") EXPECT_NE(after->read(part), before->read(part));
        else EXPECT_EQ(after->read(part), before->read(part)) << part;
    }
}

// 场景:不是 pptx、加密的 pptx(实际是 OLE 复合文档)、截断的文件。期望:打不开并说明原因,不崩溃。
TEST(SlidesPackage, RejectsFilesThatAreNotPresentations) {
    std::string error;
    EXPECT_FALSE(PptxPackage::open("hello", &error));
    EXPECT_EQ(error, "not a valid pptx package");
    EXPECT_FALSE(PptxPackage::open("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1 encrypted", &error));
    EXPECT_EQ(error, "encrypted or legacy file");
    const auto bytes = fixture();
    EXPECT_FALSE(PptxPackage::open(bytes.substr(0, bytes.size() / 2), &error));
}

// 场景:关系里的相对路径、绝对路径、带百分号编码和越界的写法。
TEST(SlidesPackage, ResolvesRelationshipTargets) {
    EXPECT_EQ(resolve_target("ppt/slides/slide1.xml", "../charts/chart1.xml"), "ppt/charts/chart1.xml");
    EXPECT_EQ(resolve_target("ppt/slides/slide1.xml", "/ppt/media/a%20b.png"), "ppt/media/a b.png");
    EXPECT_EQ(resolve_target("", "ppt/presentation.xml"), "ppt/presentation.xml");
    EXPECT_EQ(resolve_target("ppt/slides/slide1.xml", "../../../etc/passwd"), "");
    EXPECT_EQ(relative_target("ppt/slides/slide1.xml", "ppt/charts/chart2.xml"), "../charts/chart2.xml");
    EXPECT_EQ(relative_target("ppt/charts/chart2.xml", "ppt/charts/style2.xml"), "style2.xml");
}

// 回归:网页引擎复制带图表的页后,两页指向同一份图表,PowerPoint 报「无法打开文件」。
// 期望:后一页拿到自己的一份,连同样式、配色和内嵌的 Excel;前一页一个字节不变。
TEST(SlidesRepair, GivesACopiedSlideItsOwnChart) {
    const auto package = PptxPackage::open(fixture());
    ASSERT_TRUE(package);
    duplicate_like_the_engine(*package, "ppt/slides/slide6.xml");
    const auto broken = package_problems(*package);
    ASSERT_EQ(broken.size(), 1u);
    EXPECT_EQ(broken.front(), "part shared by two slides: ppt/charts/chart1.xml");

    ASSERT_TRUE(repair_for_powerpoint(*package));
    EXPECT_TRUE(package_problems(*package).empty());
    std::string chart;
    for (const auto& link : package->relationships("ppt/slides/slide7.xml")) {
        if (link.type.find("/chart") != std::string::npos) chart = link.target;
    }
    EXPECT_EQ(chart, "ppt/charts/chart2.xml");
    EXPECT_EQ(package->read(chart), package->read("ppt/charts/chart1.xml"));
    bool workbook = false;
    for (const auto& link : package->relationships(chart)) {
        EXPECT_TRUE(package->has(link.target)) << link.target;
        EXPECT_NE(link.target, "ppt/embeddings/Microsoft_Excel_Worksheet.xlsx");
        workbook = workbook || link.target.find("ppt/embeddings/") == 0;
    }
    EXPECT_TRUE(workbook);
    EXPECT_FALSE(repair_for_powerpoint(*package)); // 修过一次就稳定了
}

// 回归:复制带 SmartArt 的页同样打不开。五个图示部件都要各有一份。
TEST(SlidesRepair, GivesACopiedSlideItsOwnDiagram) {
    const auto package = PptxPackage::open(fixture());
    ASSERT_TRUE(package);
    duplicate_like_the_engine(*package, "ppt/slides/slide3.xml");
    EXPECT_EQ(package_problems(*package).size(), 5u);
    ASSERT_TRUE(repair_for_powerpoint(*package));
    EXPECT_TRUE(package_problems(*package).empty());
    const auto saved = package->save();
    ASSERT_TRUE(saved);
    EXPECT_TRUE(package_problems(*PptxPackage::open(*saved)).empty());
}

// 回归:删掉带动画的形状后,动画还指着它,PowerPoint 报「文件损坏」。
// 期望:只删指向它的那一步,另一个形状的动画和页面切换都留着。
TEST(SlidesRepair, DropsOnlyTheAnimationOfTheRemovedShape) {
    const auto package = PptxPackage::open(fixture());
    ASSERT_TRUE(package);
    const std::string slide = "ppt/slides/slide1.xml";
    const auto raw = *package->read(slide);
    const auto doc = XmlDocument::parse(raw);
    ASSERT_TRUE(doc);
    const auto shapes = doc->descendants(doc->root(), "sp");
    ASSERT_EQ(shapes.size(), 2u);
    const auto removed_id = doc->node(doc->descendant(shapes[1], "cNvPr")).value("id");
    package->write(slide, *apply_xml_edits(raw, {remove_node_edit(doc->node(shapes[1]))}));
    EXPECT_FALSE(package_problems(*package).empty());

    ASSERT_TRUE(repair_for_powerpoint(*package));
    EXPECT_TRUE(package_problems(*package).empty());
    const auto next = *package->read(slide);
    EXPECT_NE(next.find("<p:timing"), std::string::npos);
    EXPECT_NE(next.find("<p:transition"), std::string::npos);
    EXPECT_EQ(next.find("spid=\"" + removed_id + "\""), std::string::npos);
    const auto after = XmlDocument::parse(next);
    ASSERT_TRUE(after);
    EXPECT_FALSE(after->descendants(after->root(), "spTgt").empty());
}

// 场景:一页里所有带动画的形状都删了。期望:整段动画去掉,不留空壳(空的动画序列 PowerPoint 也不认)。
TEST(SlidesRepair, DropsTheWholeTimelineWhenNothingIsLeft) {
    const auto package = PptxPackage::open(fixture());
    ASSERT_TRUE(package);
    const std::string slide = "ppt/slides/slide1.xml";
    const auto raw = *package->read(slide);
    const auto doc = XmlDocument::parse(raw);
    std::vector<XmlEdit> edits;
    for (const int shape : doc->descendants(doc->root(), "sp")) edits.push_back(remove_node_edit(doc->node(shape)));
    package->write(slide, *apply_xml_edits(raw, std::move(edits)));
    ASSERT_TRUE(repair_for_powerpoint(*package));
    const auto next = *package->read(slide);
    EXPECT_EQ(next.find("<p:timing"), std::string::npos);
    EXPECT_NE(next.find("<p:transition"), std::string::npos);
}

// 场景:要保存的内容少了一个被引用的部件。期望:拒绝保存并指出是哪个,磁盘上的原文件不动。
TEST(SlidesPrepare, RefusesContentThatPowerPointCannotOpen) {
    const auto baseline = fixture();
    const auto package = PptxPackage::open(baseline);
    ASSERT_TRUE(package);
    package->remove("ppt/charts/chart1.xml");
    const auto result = prepare_for_save(*package->save(), baseline);
    ASSERT_FALSE(result.problems.empty());
    EXPECT_NE(result.problems.front().find("ppt/charts/chart1.xml"), std::string::npos);
}

// 场景:原文件本来就缺那个部件(别的软件生成的),用户只是改了一个字。期望:照常保存,不拿老毛病拦人。
TEST(SlidesPrepare, ToleratesProblemsTheFileAlreadyHad) {
    const auto flawed = PptxPackage::open(fixture());
    ASSERT_TRUE(flawed);
    flawed->remove("ppt/charts/style1.xml");
    const auto baseline = *flawed->save();
    const auto edited = PptxPackage::open(baseline);
    ASSERT_TRUE(edited);
    edited->write("ppt/slides/slide5.xml", replaced(*edited->read("ppt/slides/slide5.xml"), "上海", "北京"));
    const auto result = prepare_for_save(*edited->save(), baseline);
    EXPECT_TRUE(result.problems.empty());
    EXPECT_FALSE(result.bytes.empty());
    EXPECT_FALSE(prepare_for_save("broken", baseline).error.empty());
}

// 场景:主题里西文是等线、中文走 Hans 映射。期望:给出实际用得最多的中文字体名。
TEST(SlidesFonts, FindsTheMainEastAsianFont) {
    const auto package = PptxPackage::open(fixture());
    ASSERT_TRUE(package);
    EXPECT_EQ(main_east_asian_font(*package), "等线");
}

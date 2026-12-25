// 覆盖编辑器粘贴整页(src/adapters/slides/deck_paste.cpp):同一份、剪掉之后、换到另一份 PPT。
// 期望的规则是拿真 PowerPoint 的「插入幻灯片」对出来的。设了 ACE_SLIDES_OUT(目录)时存出的文件留在那里,拿去用真 PowerPoint 打开。
#include "ooxml/package_parts.hpp"
#include "slides/deck_pages.hpp"
#include "slides/deck_paste.hpp"
#include "slides/deck_template.hpp"
#include "test_support/slides_fixture.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <iostream>
#include <set>

using namespace acecode::slides;
using namespace acecode_test::slides;

namespace {

// 照路由的做法:贴 → 存 → 修补检查 → 重新打开。
std::string pasted(const std::string& target, const std::string& source, const SlidePaste& paste, const std::string& name) {
    const auto package = PptxPackage::open(target);
    const auto origin = PptxPackage::open(source);
    std::string error;
    EXPECT_TRUE(paste_slides(*package, *origin, paste, error)) << name << ": " << error;
    const auto saved = package->save();
    const auto prepared = prepare_for_save(*saved, target, true);
    EXPECT_TRUE(prepared.problems.empty()) << name << ": " << (prepared.problems.empty() ? "" : prepared.problems.front());
    EXPECT_FALSE(prepared.bytes.empty()) << name << ": " << prepared.error;
    if (const char* folder = std::getenv("ACE_SLIDES_OUT")) {
        std::ofstream(std::filesystem::path(folder) / ("paste-" + name + ".pptx"), std::ios::binary) << prepared.bytes;
    }
    return prepared.bytes;
}

std::string blank(const char* theme = "plain") { return new_deck(*find_deck_theme(theme)); }

std::string layout_of(const PptxPackage& package, std::size_t number) {
    const auto part = related_part(package, package.slides().at(number - 1), "/slideLayout");
    for (const auto& item : layouts(package)) if (item.part == part) return item.name;
    return {};
}

std::string master_of(const PptxPackage& package, std::size_t number) {
    return related_part(package, related_part(package, package.slides().at(number - 1), "/slideLayout"), "/slideMaster");
}

std::size_t masters(const PptxPackage& package) {
    std::size_t total = 0;
    for (const auto& link : package.relationships(package.presentation_part())) total += link.type.find("/slideMaster") != std::string::npos;
    return total;
}

// 母版和版式的编号:整份文件里不许重复,重了 PowerPoint 报文件损坏。
bool unique_design_ids(const PptxPackage& package) {
    std::set<std::string> seen;
    std::vector<std::string> parts{package.presentation_part()};
    for (const auto& link : package.relationships(parts.front())) if (link.type.find("/slideMaster") != std::string::npos) parts.push_back(link.target);
    for (const auto& part : parts) {
        const auto doc = XmlDocument::parse(*package.read(part));
        for (const auto name : {"sldMasterId", "sldLayoutId"}) {
            for (const int node : doc->descendants(0, name)) if (!seen.insert(doc->node(node).value("id")).second) return false;
        }
    }
    return true;
}

// 有版式、母版、主题和配色表。只为测某个画法手写的片段缺这些,PowerPoint 自己也打不开。
bool complete(const PptxPackage& package) {
    for (std::size_t i = 1; i <= package.slides().size(); ++i) {
        const auto master = master_of(package, i);
        const auto raw = master.empty() ? std::nullopt : package.read(master);
        const auto doc = raw ? XmlDocument::parse(*raw) : std::nullopt;
        if (!doc || doc->child(0, "clrMap") < 0 || !package.has(related_part(package, master, "/theme"))) return false;
    }
    return unique_design_ids(package) && package_problems(package).empty();
}

const std::vector<std::size_t> kAll{0, 1, 2, 3, 4, 5};

} // namespace

// 场景:在同一份 PPT 里复制第 1、2、6 页(带备注、动画、图表),贴到第 3 页后面。
// 期望:依次排在第 4 到 6 页;不多出母版和版式;备注和图表各有自己的一份,改副本不会动到原来那页。
TEST(SlidesPaste, SameDeckKeepsDesignAndCopiesOwnedParts) {
    const auto source = fixture();
    const auto before = PptxPackage::open(source);
    const auto after = PptxPackage::open(pasted(source, source, {{0, 1, 5}, 3, false, true}, "same"));
    ASSERT_EQ(after->slides().size(), 9u);
    EXPECT_EQ(masters(*after), 1u);
    EXPECT_EQ(layouts(*after).size(), layouts(*before).size());
    EXPECT_EQ(layout_of(*after, 4), layout_of(*before, 1));
    EXPECT_EQ(slide(*after, 5).doc.text(), slide(*before, 2).doc.text());
    EXPECT_EQ(notes_text(*after, after->slides()[3]), notes_text(*before, before->slides()[0]));
    EXPECT_FALSE(notes_text(*after, after->slides()[3]).empty());
    EXPECT_NE(related_part(*after, after->slides()[3], "/notesSlide"), related_part(*after, after->slides()[0], "/notesSlide"));
    EXPECT_NE(related_part(*after, after->slides()[5], "/chart"), related_part(*after, after->slides()[8], "/chart"));
}

// 场景:剪切:第 3 页(SmartArt)已经从文件里删掉,再用剪切那一刻的内容贴回第 1 页后面。
// 期望:照样贴得出来,SmartArt 的几个部件都在。
TEST(SlidesPaste, CutSlideCanBePastedBack) {
    const auto cut = edit(json::array({{{"action", "delete_slide"}, {"slide", 3}}}));
    const auto after = PptxPackage::open(pasted(*cut.package->save(), fixture(), {{2}, 1, false, true}, "cut"));
    ASSERT_EQ(after->slides().size(), 6u);
    for (const auto kind : {"/diagramData", "/diagramLayout", "/diagramQuickStyle", "/diagramColors"}) {
        EXPECT_TRUE(after->has(related_part(*after, after->slides()[1], kind))) << kind;
    }
}

// 场景:把整份样例贴进另一份 PPT,用目标主题。
// 期望(与 PowerPoint 相同):同名的版式用目标自己的,目标没有的那一个版式带过来挂在目标的母版下,不多出母版。
TEST(SlidesPaste, AnotherDeckTakesTheDestinationThemeByLayoutName) {
    const auto after = PptxPackage::open(pasted(blank("business"), fixture(), {kAll, 1}, "theme"));
    const auto before = PptxPackage::open(fixture());
    ASSERT_EQ(after->slides().size(), 7u);
    EXPECT_EQ(masters(*after), 1u);
    for (std::size_t i = 1; i <= 6; ++i) {
        EXPECT_EQ(layout_of(*after, i + 1), layout_of(*before, i));
        EXPECT_EQ(master_of(*after, i + 1), master_of(*after, 1));
    }
    EXPECT_EQ(layouts(*after).size(), layouts(*PptxPackage::open(blank())).size() + 1); // 「标题和文本」
    EXPECT_TRUE(unique_design_ids(*after));
}

// 场景:同样贴进另一份,保留源格式;贴两次。
// 期望:母版和主题跟着来,只带用到的版式;第二次认出已经搬过来的母版,不再加一份。
TEST(SlidesPaste, KeepingTheDesignBringsTheMasterOnce) {
    const auto once = pasted(blank("business"), fixture(), {{0, 1}, 1, true}, "keep");
    const auto first = PptxPackage::open(once);
    EXPECT_EQ(masters(*first), 2u);
    EXPECT_NE(master_of(*first, 2), master_of(*first, 1));
    EXPECT_EQ(master_of(*first, 2), master_of(*first, 3));
    EXPECT_EQ(layouts(*first).size(), layouts(*PptxPackage::open(blank())).size() + 2);
    const auto theme = related_part(*first, master_of(*first, 2), "/theme");
    const auto before = PptxPackage::open(fixture());
    EXPECT_EQ(first->read(theme), before->read(related_part(*before, master_of(*before, 1), "/theme")));

    const auto second = PptxPackage::open(pasted(once, fixture(), {{0, 4}, 3, true}, "keep-twice"));
    EXPECT_EQ(masters(*second), 2u);
    EXPECT_EQ(master_of(*second, 5), master_of(*second, 2));
    EXPECT_EQ(layout_of(*second, 4), layout_of(*second, 2));
    EXPECT_EQ(layouts(*second).size(), layouts(*first).size() + 1); // 只多出第 5 页的那个版式
    EXPECT_TRUE(unique_design_ids(*second));
}

// 场景:反过来,把内置外观新建的页贴进 PowerPoint 存的文件(有分节)。
// 期望:贴得进去;新页归在前一页的那个分节里 —— 漏了分节 PowerPoint 会报文件损坏。
TEST(SlidesPaste, PastedSlidesJoinTheSectionOfThePreviousSlide) {
    const auto after = PptxPackage::open(pasted(fixture(), blank("dark"), {{0}, 4, true}, "into-sections"));
    ASSERT_EQ(after->slides().size(), 7u);
    const auto doc = XmlDocument::parse(*after->read(after->presentation_part()));
    const int list = doc->child(0, "sldIdLst");
    int listed = 0;
    for (const int section : doc->descendants(0, "section")) listed += static_cast<int>(doc->descendants(section, "sldId").size());
    EXPECT_EQ(listed, static_cast<int>(doc->children(list, "sldId").size()));
}

// 场景:插入点在第一页前面,往有分节的文件里贴两页;再用 PowerPoint 存的文件当来源往空白文件最前面贴。
// 期望:依次成为第 1、2 页,归在第一个分节的最前面;原来的页往后挪、顺序不变;主题跟旁边的第一页走。
TEST(SlidesPaste, PastesBeforeTheFirstSlide) {
    const auto before = PptxPackage::open(fixture());
    const auto after = PptxPackage::open(pasted(fixture(), fixture(), {{4, 5}, 0, false, true}, "front"));
    ASSERT_EQ(after->slides().size(), 8u);
    EXPECT_EQ(slide(*after, 1).doc.text(), slide(*before, 5).doc.text());
    EXPECT_EQ(slide(*after, 2).doc.text(), slide(*before, 6).doc.text());
    for (std::size_t i = 0; i < 6; ++i) EXPECT_EQ(after->slides()[i + 2], before->slides()[i]);
    const auto doc = XmlDocument::parse(*after->read(after->presentation_part()));
    const auto listed = doc->children(doc->child(0, "sldIdLst"), "sldId");
    const auto grouped = doc->descendants(doc->descendant(0, "section"), "sldId");
    ASSERT_GE(grouped.size(), 3u);
    for (std::size_t i = 0; i < 3; ++i) EXPECT_EQ(doc->node(grouped[i]).value("id"), doc->node(listed[i]).value("id"));

    const auto other = PptxPackage::open(pasted(blank("business"), fixture(), {{0}, 0}, "front-other"));
    EXPECT_EQ(master_of(*other, 1), master_of(*other, 2));
    EXPECT_NE(other->read(other->slides()[0])->find("2026"), std::string::npos);
}

// 场景:隐藏的页贴到别的文件。期望:仍是隐藏的(与 PowerPoint 相同),其余页不受影响。
TEST(SlidesPaste, HiddenSlidesStayHidden) {
    const auto source = edit(json::array({{{"action", "set_hidden"}, {"slide", 2}}}));
    ASSERT_TRUE(source.result.ok) << source.result.error;
    const auto after = PptxPackage::open(pasted(blank(), *source.package->save(), {{0, 1}, 1}, "hidden"));
    EXPECT_EQ(slide(*after, 2).doc.node(0).value("show"), "");
    EXPECT_EQ(slide(*after, 3).doc.node(0).value("show"), "0");
}

// 场景:16:9 的页贴进 4:3 的文件(1280 x 720 → 960 x 720)。
// 期望(与 PowerPoint 存出来的数相同):对象按 0.75 等比缩小、上下居中;组合成员的坐标不动;44 磅变 33 磅,没写的 18 磅写成 13.5 磅。
TEST(SlidesPaste, FitsSlidesOfAnotherSize) {
    const auto target = PptxPackage::open(blank());
    auto main = *target->read(target->presentation_part());
    const auto at = main.find("<p:sldSz");
    ASSERT_NE(at, std::string::npos);
    main.replace(at, main.find("/>", at) + 2 - at, "<p:sldSz cx=\"9144000\" cy=\"6858000\" type=\"screen4x3\"/>");
    target->write(target->presentation_part(), main);
    const auto after = PptxPackage::open(pasted(*target->save(), fixture(), {{3, 4}, 1}, "resized"));
    const auto shapes = slide(*after, 2).doc.text();
    EXPECT_NE(shapes.find("<a:off x=\"571500\" y=\"1428750\"/><a:ext cx=\"3238500\" cy=\"1047750\"/><a:chOff x=\"762000\" y=\"762000\"/>"), std::string::npos);
    EXPECT_NE(shapes.find("<a:off x=\"3683000\" y=\"762000\"/>"), std::string::npos); // 组合里的成员
    EXPECT_NE(shapes.find("<a:off x=\"4572000\" y=\"1524000\"/><a:ext cx=\"2095500\" cy=\"952500\"/>"), std::string::npos);
    EXPECT_NE(shapes.find("sz=\"3300\""), std::string::npos);
    EXPECT_NE(shapes.find("sz=\"1350\""), std::string::npos);
    const auto table = slide(*after, 3).doc.text();
    EXPECT_NE(table.find("<a:off x=\"666750\" y=\"2190750\"/>"), std::string::npos);
    EXPECT_EQ(count(table, "<a:gridCol w=\"1905000\""), 4);
}

// 场景:第 1 页有一个跳到第 2 页的链接。分别:两页一起贴、只贴第 1 页回原文件、只贴第 1 页到别的文件。
// 期望:一起贴的指向新的那一页;贴回原文件的仍指原来那页;到了别的文件没有那一页,链接去掉、形状还在。
TEST(SlidesPaste, LinksBetweenSlidesFollowTheCopies) {
    const auto package = PptxPackage::open(fixture());
    const auto pages = package->slides();
    const auto id = acecode::ooxml::add_relationship(*package, pages[3],
        "http://schemas.openxmlformats.org/officeDocument/2006/relationships/slide", pages[1]);
    auto xml = *package->read(pages[3]);
    const auto open = xml.rfind("<p:cNvPr"); // 最上面的那个形状
    const auto close = xml.find('>', open);
    const bool closed = xml[close - 1] == '/';
    const std::string link = "<a:hlinkClick r:id=\"" + id + "\" action=\"ppaction://hlinksldjump\"/>";
    if (closed) xml.replace(close - 1, 2, ">" + link + "</p:cNvPr>");
    else xml.insert(close + 1, link);
    package->write(pages[3], xml);
    const auto source = *package->save();

    const auto both = PptxPackage::open(pasted(source, source, {{1, 3}, 6, false, true}, "links-both"));
    EXPECT_EQ(related_part(*both, both->slides()[7], "/slide"), both->slides()[6]);
    const auto alone = PptxPackage::open(pasted(source, source, {{3}, 6, false, true}, "links-same"));
    EXPECT_EQ(related_part(*alone, alone->slides()[6], "/slide"), alone->slides()[1]);
    const auto away = PptxPackage::open(pasted(blank(), source, {{3}, 1}, "links-away"));
    EXPECT_EQ(away->read(away->slides()[1])->find("hlinksldjump"), std::string::npos);
    EXPECT_EQ(slide(*away, 2).shapes.size(), slide(*package, 4).shapes.size());
}

// 场景:给的页码不存在、目标位置不存在。期望:说明原因,不崩。
TEST(SlidesPaste, RefusesPlacesThatDoNotExist) {
    const auto package = PptxPackage::open(blank());
    const auto source = PptxPackage::open(fixture());
    std::string error;
    EXPECT_FALSE(paste_slides(*package, *source, {{9}, 1}, error));
    EXPECT_NE(error.find("no slide 10"), std::string::npos) << error;
    EXPECT_FALSE(paste_slides(*package, *source, {{0}, 8}, error));
}

// 场景:ACE_SLIDES_DECKS 指定的目录里各种软件生成的 PPT,每份整份贴进样例,样例也贴进每一份,两种格式选项都试。
// 期望:没有新的结构问题。没设环境变量时跳过。
TEST(SlidesPaste, WorksForEveryDeckInAFolder) {
    const char* folder = std::getenv("ACE_SLIDES_DECKS");
    if (!folder) GTEST_SKIP();
    int number = 0;
    for (const auto& file : std::filesystem::directory_iterator(folder)) {
        const auto bytes = read_bytes(file.path());
        const auto deck = PptxPackage::open(bytes);
        if (!deck || deck->slides().empty() || !is_transitional(*deck)) continue;
        if (!complete(*deck)) continue;
        ++number;
        const auto name = acecode::path_to_utf8(file.path().stem());
        SCOPED_TRACE(file.path().u8string().c_str());
        std::vector<std::size_t> all;
        for (std::size_t i = 0; i < std::min<std::size_t>(deck->slides().size(), 12); ++i) all.push_back(i);
        for (const bool keep : {false, true}) {
            const auto tag = name + (keep ? "-keep" : "-theme");
            EXPECT_TRUE(unique_design_ids(*PptxPackage::open(pasted(fixture(), bytes, {all, 2, keep}, "from-" + tag))));
            EXPECT_TRUE(unique_design_ids(*PptxPackage::open(pasted(bytes, fixture(), {kAll, 1, keep}, "to-" + tag))));
        }
        const auto same = PptxPackage::open(pasted(bytes, bytes, {all, 1, false, true}, "same-" + name));
        EXPECT_EQ(masters(*same), masters(*deck));
        EXPECT_EQ(layouts(*same).size(), layouts(*deck).size());
    }
    std::cout << number << " decks\n";
}

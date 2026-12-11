// 覆盖新写入文字的语言标记(src/adapters/slides/deck_text.cpp)。
// PowerPoint 只按每截文字自己的 lang 决定用不用中日韩断行规则:没有 lang 的中文会把逗号排到下一行开头
// (2026-12-11 真实模型做的发布会 PPT 在 PowerPoint 里实测;只在全文默认样式里写语言没有用)。
#include "slides/deck_merge.hpp"
#include "slides/deck_template.hpp"
#include "slides/package_parts.hpp"
#include "test_support/slides_fixture.hpp"

#include <gtest/gtest.h>

#include <string>

using namespace acecode::slides;
using namespace acecode_test::slides;
using nlohmann::json;

namespace {

std::string plain_deck() { return new_deck(*find_deck_theme("plain")); }

// 往第 slide 页放一个文本框(编号 50),段落照给的 XML 原样写,模拟页面引擎或别的程序写的、不带语言的文字。
std::string with_raw_box(std::string source, const std::string& paragraphs, std::size_t slide = 1) {
    auto package = PptxPackage::open(std::move(source));
    const auto part = package->slides()[slide - 1];
    auto xml = *package->read(part);
    xml.insert(xml.rfind("</p:spTree>"),
               "<p:sp><p:nvSpPr><p:cNvPr id=\"50\" name=\"Raw\"/><p:cNvSpPr txBox=\"1\"/><p:nvPr/></p:nvSpPr><p:spPr><a:xfrm>"
               "<a:off x=\"0\" y=\"0\"/><a:ext cx=\"3000000\" cy=\"1000000\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/>"
               "</a:prstGeom></p:spPr><p:txBody><a:bodyPr/><a:lstStyle/>" + paragraphs + "</p:txBody></p:sp>");
    package->write(part, xml);
    return *package->save();
}

std::string slide_xml(const PptxPackage& package, std::size_t number) { return *package.read(package.slides().at(number - 1)); }

std::string slide_xml(const std::string& bytes, std::size_t number) { return slide_xml(*PptxPackage::open(bytes), number); }

// 两页的空白文件:封面加一页标题和内容。
std::string two_pages() {
    const auto edited = edit(plain_deck(), {{{"action", "add_slide"}, {"slide", 1}}});
    EXPECT_TRUE(edited.result.ok) << edited.result.error;
    return *edited.package->save();
}

std::string raw_paragraph(const std::string& text) { return "<a:p><a:r><a:rPr sz=\"2000\"/><a:t>" + text + "</a:t></a:r></a:p>"; }

// 写着 text 的那一截文字的 rPr;找不到这截文字时返回 "<missing>"。
std::string properties_of(const std::string& xml, const std::string& text) {
    const auto at = xml.find("<a:t>" + text + "</a:t>");
    if (at == std::string::npos) return "<missing>";
    const auto run = xml.rfind("<a:r>", at);
    return xml.substr(run + 5, at - run - 5);
}

} // namespace

// 场景:模型从零做 PPT,用文本框、表格、备注写中文,也写一句纯英文。
// 期望:中文的每一截都标 lang="zh-CN" altLang="en-US"(和 PowerPoint 自己写的一样),纯英文不加标记。
// 回归:以前这些文字都不带 lang,PowerPoint 打开后「版本，开会」断成「版本 / ，开会」,逗号排在行首。
TEST(SlidesLanguage, TagsNewChineseTextSoPowerPointKeepsPunctuationOffLineStarts) {
    const auto edited = edit(plain_deck(), {
        {{"action", "add_shape"}, {"slide", 1}, {"x", 40}, {"y", 40}, {"width", 300}, {"height", 100},
         {"text", "同一件事有多个版本，开会还要先确认哪个是最新的。"}},
        {{"action", "add_shape"}, {"slide", 1}, {"x", 40}, {"y", 200}, {"width", 300}, {"height", 100}, {"text", "Hello world"}},
        {{"action", "add_table"}, {"slide", 1}, {"x", 40}, {"y", 400}, {"width", 600}, {"rows", json::array({json::array({"地区", "收入"}), json::array({"North", "12"})})}},
        {{"action", "set_notes"}, {"slide", 1}, {"text", "讲稿，第一句"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto xml = slide_xml(*edited.package, 1);
    for (const auto* text : {"同一件事有多个版本，开会还要先确认哪个是最新的。", "地区", "收入"}) {
        const auto properties = properties_of(xml, text);
        EXPECT_NE(properties.find("lang=\"zh-CN\""), std::string::npos) << text << " " << properties;
        EXPECT_NE(properties.find("altLang=\"en-US\""), std::string::npos) << text << " " << properties;
    }
    for (const auto* text : {"Hello world", "North", "12"}) {
        EXPECT_EQ(properties_of(xml, text).find("lang="), std::string::npos) << text << " " << properties_of(xml, text);
    }
    const auto notes = *edited.package->read(related_part(*edited.package, edited.package->slides()[0], "/notesSlide"));
    EXPECT_NE(properties_of(notes, "讲稿，第一句").find("lang=\"zh-CN\""), std::string::npos) << notes;
}

// 场景:台湾用户的文件里文字都标着 zh-TW;另写一句带假名的日文。
// 期望:新写的中文跟着用 zh-TW(换成 zh-CN 会让 PowerPoint 改用简体的字体映射);有假名的标 ja-JP。
TEST(SlidesLanguage, FollowsTheLanguageAlreadyInTheSlide) {
    auto package = PptxPackage::open(fixture());
    const auto part = package->slides()[0];
    auto xml = *package->read(part);
    for (auto at = xml.find("\"zh-CN\""); at != std::string::npos; at = xml.find("\"zh-CN\"", at)) xml.replace(at, 7, "\"zh-TW\"");
    package->write(part, xml);
    const auto edited = edit(*package->save(), {
        {{"action", "add_shape"}, {"slide", 1}, {"x", 40}, {"y", 600}, {"width", 300}, {"height", 60}, {"text", "下一季的重點"}},
        {{"action", "add_shape"}, {"slide", 1}, {"x", 400}, {"y", 600}, {"width", 300}, {"height", 60}, {"text", "こんにちは、世界"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto saved = slide_xml(*edited.package, 1);
    EXPECT_NE(properties_of(saved, "下一季的重點").find("lang=\"zh-TW\""), std::string::npos) << properties_of(saved, "下一季的重點");
    EXPECT_NE(properties_of(saved, "こんにちは、世界").find("lang=\"ja-JP\""), std::string::npos);
}

// 场景:别的程序写的文本框,两段都不带语言;只改第二段,再原样写一遍全文。
// 期望:没改的第一段一个字节不动(仍然不带语言);改过的第二段标上语言、并成一截;全文原样写回时整页不变。
TEST(SlidesLanguage, LeavesUntouchedParagraphsByteForByte) {
    const std::string first = "<a:p><a:r><a:rPr sz=\"2000\"/><a:t>第一段，没有语言</a:t></a:r></a:p>";
    const auto source = with_raw_box(plain_deck(), first + "<a:p><a:r><a:rPr sz=\"2000\"/><a:t>第二段</a:t></a:r></a:p>");
    const auto edited = edit(source, {{{"action", "set_text"}, {"slide", 1}, {"shape", 50}, {"text", "第一段，没有语言\n第二段改了"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto xml = slide_xml(*edited.package, 1);
    EXPECT_NE(xml.find(first), std::string::npos) << xml;
    const auto properties = properties_of(xml, "第二段改了");
    EXPECT_NE(properties.find("lang=\"zh-CN\""), std::string::npos) << properties;
    EXPECT_NE(properties.find("sz=\"2000\""), std::string::npos) << properties;

    const auto same = edit(source, {{{"action", "set_text"}, {"slide", 1}, {"shape", 50}, {"text", "第一段，没有语言\n第二段"}}});
    ASSERT_TRUE(same.result.ok) << same.result.error;
    EXPECT_EQ(slide_xml(*same.package, 1), slide_xml(*PptxPackage::open(source), 1));
}

// 场景:把英文那一截换成中文,同一段里另一截英文不动。
// 期望:换上的中文改标 zh-CN,原来的 en-US 放进 altLang;没动的英文那截保持 en-US。
TEST(SlidesLanguage, ChineseWrittenOverEnglishGetsAnEastAsianLanguage) {
    const auto source = with_raw_box(plain_deck(),
        "<a:p><a:r><a:rPr lang=\"en-US\" sz=\"2000\"/><a:t>Plan A</a:t></a:r><a:r><a:rPr lang=\"en-US\" b=\"1\"/><a:t> today</a:t></a:r></a:p>");
    const auto edited = edit(source, {{{"action", "replace_text"}, {"slide", 1}, {"find", "Plan A"}, {"replace", "方案甲"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto xml = slide_xml(*edited.package, 1);
    const auto changed = properties_of(xml, "方案甲");
    EXPECT_NE(changed.find("lang=\"zh-CN\""), std::string::npos) << changed;
    EXPECT_NE(changed.find("altLang=\"en-US\""), std::string::npos) << changed;
    EXPECT_EQ(properties_of(xml, " today"), "<a:rPr lang=\"en-US\" b=\"1\"/>");
}

// 场景:编辑器存盘。磁盘上第 1 页有一个不带语言的旧文本框;这次只在第 2 页用引擎新写了一个中文文本框。
// 期望:编辑器存的(tag_languages)给第 2 页的新文字补上 zh-CN;没改过的第 1 页一个字节不动;对话工具那条路不补。
// 回归:以前编辑器里新建文本框打的中文不带语言,在 PowerPoint 里长段落的逗号会排到行首。
TEST(SlidesLanguage, EditorSavesTagOnlyThePartsTheyChanged) {
    const auto disk = with_raw_box(two_pages(), raw_paragraph("旧的文字，没有语言"));
    const auto editor = with_raw_box(disk, raw_paragraph("引擎写的文字，没有语言"), 2);
    const auto saved = prepare_for_save(editor, disk, true);
    ASSERT_TRUE(saved.problems.empty()) << saved.problems.front();
    EXPECT_NE(properties_of(slide_xml(saved.bytes, 2), "引擎写的文字，没有语言").find("lang=\"zh-CN\""), std::string::npos)
        << properties_of(slide_xml(saved.bytes, 2), "引擎写的文字，没有语言");
    EXPECT_EQ(slide_xml(saved.bytes, 1), slide_xml(disk, 1));
    const auto plain = prepare_for_save(editor, disk);
    EXPECT_EQ(properties_of(slide_xml(plain.bytes, 2), "引擎写的文字，没有语言"), "<a:rPr sz=\"2000\"/>");
}

// 场景:用户在编辑器里打了一段字(存盘时补了语言),对话里的 AI 接着改了第 2 页标题,用户又在同一个文本框里接着打字,
// 存盘时发现文件变了,走合并。编辑器手里的 base、mine 都是自己的字节,不带存盘时补的标记。
// 期望:不算冲突;合并结果里有用户新打的字(带语言),也有 AI 改的标题。
// 回归:三边不先补齐的话,存盘补的标记会被当成「别处改了这个文本框」,和用户的修改撞上,弹出不该有的冲突。
TEST(SlidesLanguage, MergeDoesNotTreatTagsAddedOnSaveAsChanges) {
    const auto pages = two_pages();
    const auto base = with_raw_box(pages, raw_paragraph("正在输入"));
    const auto mine = with_raw_box(pages, raw_paragraph("正在输入，又多打了几个字"));
    const auto disk = prepare_for_save(base, pages, true).bytes;
    ASSERT_NE(slide_xml(disk, 1), slide_xml(base, 1));
    const auto theirs = edit(disk, {{{"action", "set_text"}, {"slide", 2}, {"shape", 2}, {"text", "对话里改的标题"}}});
    ASSERT_TRUE(theirs.result.ok) << theirs.result.error;
    const auto merged = merge_decks(base, mine, *theirs.package->save());
    ASSERT_TRUE(merged);
    const auto first = slide_xml(*merged, 1);
    EXPECT_NE(properties_of(first, "正在输入，又多打了几个字").find("lang=\"zh-CN\""), std::string::npos) << first;
    EXPECT_NE(slide_xml(*merged, 2).find("对话里改的标题"), std::string::npos);
}

// 覆盖新写入文字的语言标记(src/adapters/slides/deck_text.cpp)。
// PowerPoint 只按每截文字自己的 lang 决定用不用中日韩断行规则:没有 lang 的中文会把逗号排到下一行开头
// (2026-12-11 真实模型做的发布会 PPT 在 PowerPoint 里实测;只在全文默认样式里写语言没有用)。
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

// 往第一页放一个文本框(编号 50),段落照给的 XML 原样写,模拟别的程序写的、不带语言的文字。
std::string with_raw_box(std::string source, const std::string& paragraphs) {
    auto package = PptxPackage::open(std::move(source));
    const auto part = package->slides()[0];
    auto xml = *package->read(part);
    xml.insert(xml.rfind("</p:spTree>"),
               "<p:sp><p:nvSpPr><p:cNvPr id=\"50\" name=\"Raw\"/><p:cNvSpPr txBox=\"1\"/><p:nvPr/></p:nvSpPr><p:spPr><a:xfrm>"
               "<a:off x=\"0\" y=\"0\"/><a:ext cx=\"3000000\" cy=\"1000000\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/>"
               "</a:prstGeom></p:spPr><p:txBody><a:bodyPr/><a:lstStyle/>" + paragraphs + "</p:txBody></p:sp>");
    package->write(part, xml);
    return *package->save();
}

std::string slide_xml(const PptxPackage& package, std::size_t number) { return *package.read(package.slides().at(number - 1)); }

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

// 覆盖 src/adapters/slides/xml_spans:改 PPT 时只动要改的字节,全靠这里记的位置准。
#include "slides/xml_spans.hpp"

#include <gtest/gtest.h>

using namespace acecode::slides;

// 场景:带声明、注释、命名空间、自闭合和实体的普通 OOXML 片段。
// 期望:元素的层级、属性值、文字都读对,位置能切回原文。
TEST(SlidesXmlSpans, ReadsStructureAndPositions) {
    const std::string text =
        "<?xml version=\"1.0\"?>\r\n<!-- note --><p:sld xmlns:p=\"P\" xmlns:a='A'>"
        "<a:t x=\"1 &lt; 2\">甲 &amp; 乙</a:t><a:br/></p:sld>";
    const auto doc = XmlDocument::parse(text);
    ASSERT_TRUE(doc);
    EXPECT_EQ(doc->node(doc->root()).local, "sld");
    const int run = doc->child(doc->root(), "t");
    ASSERT_GE(run, 0);
    EXPECT_EQ(doc->node(run).value("x"), "1 < 2");
    EXPECT_EQ(doc->text_of(run), "甲 & 乙");
    EXPECT_EQ(text.substr(doc->node(run).begin, 4), "<a:t");
    const int br = doc->child(doc->root(), "br");
    EXPECT_TRUE(doc->node(br).self_closing);
    EXPECT_EQ(text.substr(doc->node(br).begin, doc->node(br).end - doc->node(br).begin), "<a:br/>");
    EXPECT_EQ(doc->prefix_for(run, "A"), "a");
    EXPECT_FALSE(doc->prefix_for(run, "missing"));
}

// 场景:不成对的标签、截断、DTD、两个根元素、属性粘在一起。
// 期望:一律解析失败,而不是猜着往下走 —— 猜错了会把用户的文件写坏。
TEST(SlidesXmlSpans, RejectsMalformedInput) {
    for (const auto* bad : {"", "text", "<a><b></a></b>", "<a", "<a x=\"1>", "<a></a><b/>", "<a/>tail",
                            "<!DOCTYPE a [<!ENTITY x \"y\">]><a>&x;</a>", "<a x=\"1\"y=\"2\"/>", "</a>"}) {
        EXPECT_FALSE(XmlDocument::parse(bad)) << bad;
    }
    // 嵌套太深的文件只会是攻击,256 层之内的正常文件不受影响。
    std::string deep;
    for (int i = 0; i < 300; ++i) deep += "<a>";
    for (int i = 0; i < 300; ++i) deep += "</a>";
    EXPECT_FALSE(XmlDocument::parse(deep));
}

// 场景:改一个属性、加一个属性、删一个元素,三处修改一起应用。
// 期望:其余字节一个不变;被删元素里面的小修改跟着丢掉。
TEST(SlidesXmlSpans, AppliesEditsWithoutTouchingTheRest) {
    const std::string text = "<r>  <a x='1'/><!--k--><b><c y=\"2\"/></b>\n<d/></r>";
    const auto doc = XmlDocument::parse(text);
    ASSERT_TRUE(doc);
    const auto& a = doc->node(doc->child(0, "a"));
    const auto& b = doc->node(doc->child(0, "b"));
    const auto& c = doc->node(doc->descendant(0, "c"));
    const auto& d = doc->node(doc->child(0, "d"));
    const auto next = apply_xml_edits(text, {
        set_attribute_edit(c, "y", "3"), set_attribute_edit(d, "n", "\"&\n"), remove_node_edit(b),
        set_attribute_edit(a, "x", "9")});
    ASSERT_TRUE(next);
    EXPECT_EQ(*next, "<r>  <a x=\"9\"/><!--k-->\n<d n=\"&quot;&amp;&#10;\"/></r>");
}

// 场景:两处修改互相压着一半,说明调用方算错了位置。期望:拒绝,而不是写出半截内容。
TEST(SlidesXmlSpans, RejectsOverlappingEdits) {
    EXPECT_FALSE(apply_xml_edits("abcdef", {{0, 3, "x"}, {2, 5, "y"}}));
    EXPECT_FALSE(apply_xml_edits("abc", {{2, 9, ""}}));
    EXPECT_EQ(apply_xml_edits("abc", {{1, 1, "-"}, {1, 1, "+"}}), "a-+bc"); // 同一处的两次插入按给出的顺序
}

// 场景:要写进文件的文字里有控制字符(从终端粘贴来的)。期望:去掉,XML 不允许它们,留着 PowerPoint 打不开。
TEST(SlidesXmlSpans, EscapesTextForXml) {
    EXPECT_EQ(xml_escape_text(std::string("a\x01<b>&\tc", 8)), "a&lt;b&gt;&amp;\tc");
    EXPECT_EQ(xml_unescape("&#x4E2D;&#25991;&unknown;&amp;lt;"), "中文&unknown;&lt;");
}

// 场景:元素用了没声明的前缀。期望:只在最外层补一次,里面的不重复;文档别处声明过的按那个含义补;
// 都齐全时一个字节不动。
TEST(SlidesXmlSpans, DeclaresMissingPrefixesOnTheOutermostElement) {
    const std::string complete = "<p:x xmlns:p=\"P\"><p:y/></p:x>";
    EXPECT_EQ(declare_prefixes(complete), complete);
    const std::string broken = "<p:x xmlns:p=\"P\"><q:a xmlns:q=\"Q\"/><q:b><q:c q:d=\"1\"/></q:b></p:x>";
    EXPECT_EQ(undeclared_prefixes(*XmlDocument::parse(broken)), std::vector<std::string>{"q"});
    EXPECT_EQ(declare_prefixes(broken),
              "<p:x xmlns:p=\"P\"><q:a xmlns:q=\"Q\"/><q:b xmlns:q=\"Q\"><q:c q:d=\"1\"/></q:b></p:x>");
}

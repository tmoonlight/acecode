#include "tui/markdown/markdown_plain_text.hpp"

#include <gtest/gtest.h>

namespace acecode::markdown {
namespace {

// 场景:终端版完成通知的正文是一条带标题、加粗、列表、链接的回复。
// 期望:得到单行纯文字。回归:系统弹框曾直接显示「**已修好**」和「## 结果」。
TEST(MarkdownPlainText, RemovesFormattingMarks) {
    EXPECT_EQ(markdown_to_plain_text(
                  u8"## 结果\n\n**已修好**登录:\n\n- 改了 `auth.js`\n  - [x] 见 [说明](docs/a.md)\n\n> 请重启"),
              u8"结果 已修好登录: 改了 auth.js 见 说明 请重启");
}

// 场景:星号、井号、尖括号本来就是内容。
// 期望:原样保留,尤其是会被当成 HTML 标签的 vector<int>。
TEST(MarkdownPlainText, KeepsLiteralSymbols) {
    EXPECT_EQ(markdown_to_plain_text(u8"用 C# 写,匹配 `**/*`,见 #12,vector<int>"),
              u8"用 C# 写,匹配 **/*,见 #12,vector<int>");
}

// 场景:正文夹着代码块和表格。
// 期望:通知只有三行,跳过它们,只留说明文字。
TEST(MarkdownPlainText, SkipsCodeAndTablesWhenProseExists) {
    EXPECT_EQ(markdown_to_plain_text(u8"改好了:\n```js\nlet a\n```\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n请看"),
              u8"改好了: 请看");
}

// 场景:整条回复只有代码、表格或图。
// 期望:显示其中的文字,图用占位提示;不能返回空串,否则通知会写成「(空白回合)」。
TEST(MarkdownPlainText, FallsBackToCodeOrTableText) {
    EXPECT_EQ(markdown_to_plain_text("```js\nlet a = 1;\nrun();\n```"), "let a = 1; run();");
    EXPECT_EQ(markdown_to_plain_text("| a | b |\n|---|---|\n| 1 | 2 |"), "a b 1 2");
    const auto figure = markdown_to_plain_text("```visual\n<div>x</div>\n```");
    EXPECT_FALSE(figure.empty());
    EXPECT_EQ(figure.find("<div>"), std::string::npos);
}

// 场景:没有正文的回合。
// 期望:返回空串,由通知层填默认文案。
TEST(MarkdownPlainText, EmptyInputStaysEmpty) {
    EXPECT_EQ(markdown_to_plain_text(""), "");
    EXPECT_EQ(markdown_to_plain_text(" \n\n "), "");
}

} // namespace
} // namespace acecode::markdown

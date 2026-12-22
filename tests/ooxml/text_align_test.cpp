// 覆盖新旧文字的比对(src/adapters/ooxml/text_align.cpp)。PPT 和 Word 改文字都靠它决定哪些字原样留着。
#include "ooxml/text_align.hpp"

#include <gtest/gtest.h>

using namespace acecode::ooxml;

namespace {

// 写成 [旧→新] 的样子;顺便核对换完就是新文字。
std::string shown(const std::string& before, const std::string& after) {
    std::string out;
    std::string rebuilt;
    std::size_t at = 0;
    for (const auto& change : text_changes(before, after)) {
        const auto kept = before.substr(at, change.begin - at);
        out += kept + "[" + before.substr(change.begin, change.end - change.begin) + "→" + change.insert + "]";
        rebuilt += kept + change.insert;
        at = change.end;
    }
    EXPECT_EQ(rebuilt + before.substr(at), after);
    return out + before.substr(at);
}

} // namespace

// 场景:一段里改了前后两处。期望:中间没改的字不算在内 ——
// 只算一整段差异的话,中间的粗体、颜色、链接、公式会跟着一起被换掉。
TEST(OoxmlTextAlign, FindsEachChangedPlace) {
    EXPECT_EQ(shown("收入 1200 万元,详见 报告", "总收入 1200 万元,请看 报告"), "[→总]收入 1200 万元,[详见→请看] 报告");
    EXPECT_EQ(shown("公式:[[equation]]", "勾股定理:[[equation]](直角)"), "[公式→勾股定理]:[[equation]][→(直角)]");
    EXPECT_EQ(shown("同样的字", "同样的字"), "同样的字");
    EXPECT_EQ(shown("", "新写的"), "[→新写的]");
    EXPECT_EQ(shown("全部删掉", ""), "[全部删掉→]");
    EXPECT_EQ(shown("前面删掉后面留着", "后面留着"), "[前面删掉→]后面留着");
}

// 场景:英文单词、数字、整句重写。期望:单词和数字整个换,不拆成字母;零星撞上的一个字不单独留下。
TEST(OoxmlTextAlign, KeepsWordsWhole) {
    EXPECT_EQ(shown("grew 1200 units", "grows 1300 units"), "[grew 1200→grows 1300] units");
    EXPECT_EQ(shown("我们的计划", "你家的方案"), "[我们的计划→你家的方案]");
}

// 场景:很长的两段完全不同的文字。期望:当成一处整体替换,不去做开销很大的逐字比对。
TEST(OoxmlTextAlign, FallsBackOnVeryLongText) {
    std::string before;
    std::string after;
    for (int i = 0; i < 5000; ++i) {
        before += "甲";
        after += "乙";
    }
    EXPECT_EQ(text_changes(before, after).size(), 1u);
}

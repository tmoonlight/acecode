// 覆盖 Word / Excel 撤销历史(src/apps/web/document_history.cpp)的先后和用量上限。
#include "web/document_history.hpp"

#include <gtest/gtest.h>

using acecode::web::DocumentHistory;

// 场景:改三次、撤销两次、再改一次。期望:撤销按后进先出;新的修改清掉没重做的;接连的两步共用中间那份内容。
TEST(DocumentHistory, StepsBackAndForth) {
    DocumentHistory history;
    EXPECT_FALSE(history.next("a", false));
    history.record("a", "0", "1", false);
    history.record("a", "1", "2", true);
    history.record("a", "2", "3", false);
    auto step = history.next("a", false);
    ASSERT_TRUE(step);
    EXPECT_EQ(*step->after, "3");
    EXPECT_FALSE(history.next("a", true));
    history.moved("a", step->id, false);
    history.moved("a", step->id, false); // 同一步报告两次(两个窗口同时按)只算一次
    step = history.next("a", false);
    EXPECT_EQ(*step->before + *step->after, "12");
    EXPECT_TRUE(step->comments_only);
    history.moved("a", step->id, false);
    EXPECT_EQ(*history.next("a", true)->after, "2");
    history.record("a", "1", "x", false);
    EXPECT_FALSE(history.available("a").redo);
    const auto latest = history.next("a", false);
    history.moved("a", latest->id, false);
    EXPECT_EQ(latest->before, history.next("a", false)->after); // 同一份内存,不是两份一样的
    EXPECT_FALSE(history.available("b").undo);
}

// 场景:改了 40 次;以及几份大文件加起来超过上限。
// 期望:每份最多留 30 步;超过上限先丢最久没动的文件,正在改的这份至少还能退一步。
TEST(DocumentHistory, StaysWithinItsLimits) {
    DocumentHistory history;
    for (int i = 0; i < 40; ++i) history.record("a", std::to_string(i), std::to_string(i + 1), false);
    int steps = 0;
    while (const auto step = history.next("a", false)) {
        history.moved("a", step->id, false);
        ++steps;
    }
    EXPECT_EQ(steps, 30);

    const std::size_t big = 20 * 1024 * 1024;
    history.record("b", std::string(big, 'b'), std::string(big, 'c'), false);
    history.record("c", std::string(big, 'd'), std::string(big, 'e'), false);
    EXPECT_FALSE(history.available("a").redo);
    EXPECT_FALSE(history.available("b").undo);
    EXPECT_TRUE(history.available("c").undo);
}

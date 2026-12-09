#include <gtest/gtest.h>

#include "remote_control/rc_session_navigation.hpp"

namespace {

using acecode::rc::RcSessionTarget;

RcSessionTarget target(std::string id, std::string updated, std::string title = {}) {
    RcSessionTarget value;
    value.session_id = std::move(id);
    value.updated_at = std::move(updated);
    value.title = std::move(title);
    value.workspace_label = "workspace";
    return value;
}

} // namespace

TEST(RcSessionNavigation, ChunkingNeverSplitsUtf8Codepoints) {
    const std::string text = "你好吗世界";
    const auto chunks = acecode::rc::chunk_rc_session_output(text, 4);
    ASSERT_EQ(chunks.size(), 5u);
    EXPECT_EQ(chunks[0], "你");
    EXPECT_EQ(chunks[1], "好");
    EXPECT_EQ(chunks[2], "吗");
    EXPECT_EQ(chunks[3], "世");
    EXPECT_EQ(chunks[4], "界");
    std::string joined;
    for (const auto& chunk : chunks) joined += chunk;
    EXPECT_EQ(joined, text);
}

// 场景:消息通道的会话列表按 sort_rc_session_targets 排序,用户按编号选择。
// 期望:无搜索时按更新时间新到旧;搜索时内容命中分高的排前;编号从 1 开始,越界返回空。
TEST(RcSessionNavigation, RankingAndSnapshotSelectionAreStable) {
    std::vector<RcSessionTarget> items{
        target("old", "2026-01-01T00:00:00Z", "old title"),
        target("new", "2026-01-03T00:00:00Z", "new title"),
        target("middle", "2026-01-02T00:00:00Z", "needle title"),
    };
    items[0].content_match_score = 9;
    acecode::rc::sort_rc_session_targets(items);
    ASSERT_EQ(items.front().session_id, "new");
    acecode::rc::sort_rc_session_targets(items, /*prefer_content_matches=*/true);
    ASSERT_EQ(items.front().session_id, "old");

    const auto selected = acecode::rc::select_rc_session_snapshot(items, 2);
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ(selected->session_id, "new");
    EXPECT_FALSE(acecode::rc::select_rc_session_snapshot(items, 0).has_value());
    EXPECT_FALSE(acecode::rc::select_rc_session_snapshot(items, 4).has_value());
}

// 场景:长列表按行切段发给 IM(单条消息有长度上限)。
// 期望:优先在换行处切、不丢行,拼回去内容完整。
TEST(RcSessionNavigation, ChunksAtLineBreaksWithoutLosingRows) {
    std::string listing = "All sessions:";
    for (int i = 0; i < 14; ++i) {
        listing += "\n" + std::to_string(i + 1) + ". long session title " + std::to_string(i);
    }
    const auto chunks = acecode::rc::chunk_rc_session_output(listing, 80);
    ASSERT_GT(chunks.size(), 1u);
    std::string joined;
    for (const auto& chunk : chunks) {
        EXPECT_LE(chunk.size(), 80u);
        joined += chunk;
    }
    EXPECT_NE(joined.find("1. long session title 0"), std::string::npos);
    EXPECT_NE(joined.find("14. long session title 13"), std::string::npos);
}

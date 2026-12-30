// 覆盖 src/web/handlers/fork_handler.cpp 的纯函数:
//   - compute_fork_title: 命名规则各分支 + UTF-8 截断
//   - locate_fork_message: 找到/找不到/id 重复时按位置定位
//
// fork 操作的命名 + 寻址逻辑都在这两个函数里;其它(IO、registry)在 server.cpp
// 由 route handler 胶水调用,不在单测覆盖。

#include <gtest/gtest.h>

#include "web/handlers/fork_handler.hpp"
#include "agent/event_payload/message_payload.hpp"
#include "session/session_storage.hpp"
#include "llm/llm_provider.hpp"

#include <string>
#include <vector>

using acecode::ChatMessage;
using acecode::SessionMeta;
using acecode::web::compute_fork_title;
using acecode::web::compute_message_id;
using acecode::web::ForkMessagePosition;
using acecode::web::locate_fork_message;

namespace {
SessionMeta make_meta(const std::string& id, const std::string& title = "",
                       const std::string& summary = "",
                       const std::string& forked_from = "") {
    SessionMeta m;
    m.id = id;
    m.title = title;
    m.summary = summary;
    m.forked_from = forked_from;
    return m;
}
} // namespace

// 场景:无 sibling + 有 source title → "分叉1:<title>"。
TEST(ForkHandler, FirstForkWithTitle) {
    SessionMeta src = make_meta("S", "重构 auth");
    auto title = compute_fork_title(src, {src}, "");
    EXPECT_EQ(title, "分叉1:重构 auth");
}

// 场景:有 1 个 sibling(forked_from == S) → N=2。
TEST(ForkHandler, SiblingCountIncrementsN) {
    SessionMeta src = make_meta("S", "重构 auth");
    SessionMeta first_fork = make_meta("F1", "分叉1:重构 auth", "", "S");
    auto title = compute_fork_title(src, {src, first_fork}, "");
    EXPECT_EQ(title, "分叉2:重构 auth");
}

// 场景:多个 sibling 但只有部分 forked_from == S(其它属于别的源)→ 只数自己的。
TEST(ForkHandler, OnlyOwnSiblingsCounted) {
    SessionMeta src = make_meta("S", "T");
    SessionMeta my1 = make_meta("F1", "x", "", "S");
    SessionMeta my2 = make_meta("F2", "x", "", "S");
    SessionMeta other = make_meta("OF1", "x", "", "OTHER_SRC");
    auto title = compute_fork_title(src, {src, my1, my2, other}, "");
    EXPECT_EQ(title, "分叉3:T");  // 2 个我的 sibling + 1 = 3
}

// 场景:当前 source 是一个已有 fork("分叉1:T")时,新 fork 不应嵌套成
// "分叉1:分叉1:T",而是复用原始标题并避开已有 title → "分叉2:T"。
TEST(ForkHandler, ForkOfForkStripsExistingForkPrefixAndAvoidsCollision) {
    SessionMeta src = make_meta("F1", "分叉1:T", "", "S");
    auto title = compute_fork_title(src, {src}, "");
    EXPECT_EQ(title, "分叉2:T");
}

// 场景:即便 forked_from 不属于当前 source,只要默认标题会撞名,也要递增。
TEST(ForkHandler, TitleCollisionIncrementsEvenForOtherSource) {
    SessionMeta src = make_meta("S", "T");
    SessionMeta other = make_meta("OF1", "分叉1:T", "", "OTHER_SRC");
    auto title = compute_fork_title(src, {src, other}, "");
    EXPECT_EQ(title, "分叉2:T");
}

// 场景:source 没 title 时降级到 summary。
TEST(ForkHandler, FallsBackToSummaryWhenTitleEmpty) {
    SessionMeta src = make_meta("S", "", "user 的第一条消息");
    auto title = compute_fork_title(src, {src}, "");
    EXPECT_EQ(title, "分叉1:user 的第一条消息");
}

// 场景:source title 超过 50 个 codepoint → 截断 + `…`。
// (注:用 ASCII 50 字符确保 codepoint 计数好验证。)
TEST(ForkHandler, LongTitleTruncatedTo50Codepoints) {
    std::string long_title(60, 'a');  // 60 字符,全 ASCII
    SessionMeta src = make_meta("S", long_title);
    auto title = compute_fork_title(src, {src}, "");
    // "分叉1:" 前缀 + 50 a + 省略号
    std::string expected_body = std::string(50, 'a') + "\xE2\x80\xA6";
    EXPECT_EQ(title, "分叉1:" + expected_body);
}

// 场景:中文 title 的 codepoint 截断 — 50 个中文字 = 150 字节 UTF-8,但还是 50 cp。
TEST(ForkHandler, LongCjkTitleTruncatedByCodepoint) {
    std::string cjk;
    for (int i = 0; i < 60; ++i) cjk += "重";  // 每个 3 字节
    SessionMeta src = make_meta("S", cjk);
    auto title = compute_fork_title(src, {src}, "");
    std::string expected_body;
    for (int i = 0; i < 50; ++i) expected_body += "重";
    expected_body += "\xE2\x80\xA6";
    EXPECT_EQ(title, "分叉1:" + expected_body);
}

// 场景:显式 title 直通,不做命名/截断处理。
TEST(ForkHandler, ExplicitTitlePassThrough) {
    SessionMeta src = make_meta("S", "重构 auth");
    auto title = compute_fork_title(src, {src}, "我的自定义 title");
    EXPECT_EQ(title, "我的自定义 title");
}

// 场景:显式 title 全空白(空格 / tab)视作未提供,走自动命名。
TEST(ForkHandler, BlankExplicitTitleFallsBackToAuto) {
    SessionMeta src = make_meta("S", "T");
    auto title = compute_fork_title(src, {src}, "   \t  ");
    EXPECT_EQ(title, "分叉1:T");
}

// 场景:source title + summary 都空 → "分叉N:" 后面没东西(边缘但合法)。
TEST(ForkHandler, EmptyTitleAndSummary) {
    SessionMeta src = make_meta("S");
    auto title = compute_fork_title(src, {src}, "");
    EXPECT_EQ(title, "分叉1:");
}

namespace {

ChatMessage make_message(const std::string& role, const std::string& content, const std::string& uuid = "") {
    ChatMessage msg;
    msg.role = role;
    msg.content = content;
    msg.uuid = uuid;
    return msg;
}

ForkMessagePosition between(const std::string& after, const std::string& before, std::size_t same_id_after = 0) {
    return ForkMessagePosition{after, before, same_id_after};
}

// task_complete 的结果是写给模型的固定回执,不带时间戳,每一轮都一样。
constexpr const char* kReceipt = "Shown in the next-step box.";

// 三轮提问,每轮以 task_complete 收尾:下标 1 / 3 / 5 是三条 id 相同的「总结」。
std::vector<ChatMessage> three_completed_turns() {
    return {make_message("user", "q1", "u-1"), make_message("tool", kReceipt),
            make_message("user", "q2", "u-2"), make_message("tool", kReceipt),
            make_message("user", "q3", "u-3"), make_message("tool", kReceipt)};
}

} // namespace

// 场景:id 只对应一条消息(用户消息的 uuid、正文独一无二的回复)。
// 期望:不带位置也能找到。
TEST(ForkHandler, LocatesMessageWithUniqueId) {
    const std::vector<ChatMessage> msgs = {make_message("user", "a", "u-1"),
        make_message("assistant", "b"), make_message("user", "c", "u-2")};
    EXPECT_EQ(locate_fork_message(msgs, compute_message_id(msgs[1]), std::nullopt).index, 1u);
    EXPECT_EQ(locate_fork_message(msgs, "u-1", std::nullopt).index, 0u);
}

// 场景:记录里没有这个 id,或请求里 id 为空。
// 期望:找不到,且不算「位置对不上」;空 id 不能误指第一条。
TEST(ForkHandler, MissingOrEmptyIdIsNotFound) {
    const std::vector<ChatMessage> msgs = {make_message("user", "a", "u-1")};
    for (const std::string id : {"does-not-exist", ""}) {
        const auto lookup = locate_fork_message(msgs, id, std::nullopt);
        EXPECT_FALSE(lookup.index.has_value());
        EXPECT_FALSE(lookup.ambiguous);
    }
}

// 场景:连续三轮都以 task_complete 收尾,分别在每一轮的「总结」上点分叉。
// 期望:各自定位到自己那一轮。
// 回归表现:三条总结 id 相同,以前一律取第一条,点第三轮的总结得到的是第一轮的会话。
TEST(ForkHandler, RepeatedCompletionReceiptResolvesToTheClickedTurn) {
    const auto msgs = three_completed_turns();
    const auto id = compute_message_id(msgs[1]);
    ASSERT_EQ(id, compute_message_id(msgs[5]));  // 前提:确实撞 id
    EXPECT_EQ(locate_fork_message(msgs, id, between("u-1", "u-2")).index, 1u);
    EXPECT_EQ(locate_fork_message(msgs, id, between("u-2", "u-3")).index, 3u);
    EXPECT_EQ(locate_fork_message(msgs, id, between("u-3", "")).index, 5u);
    // 更早的提问还没翻出来时,前面那条用户消息为空。
    EXPECT_EQ(locate_fork_message(msgs, id, between("", "u-2")).index, 1u);
}

// 场景:同一轮里模型说了三遍一样的话(后台任务叫醒、目标续跑时也是一轮里好几条总结)。
// 期望:same_id_after 从后往前数;比实际条数多时停在这一轮最早那条,不越到上一轮。
TEST(ForkHandler, RepeatedReplyInsideOneTurnCountsFromTheEnd) {
    const std::vector<ChatMessage> msgs = {make_message("user", "q1", "u-1"), make_message("assistant", "继续"),
        make_message("user", "q2", "u-2"), make_message("assistant", "继续"),
        make_message("assistant", "继续"), make_message("assistant", "继续"), make_message("user", "q3", "u-3")};
    const auto id = compute_message_id(msgs[1]);
    EXPECT_EQ(locate_fork_message(msgs, id, between("u-2", "u-3", 0)).index, 5u);
    EXPECT_EQ(locate_fork_message(msgs, id, between("u-2", "u-3", 2)).index, 3u);
    EXPECT_EQ(locate_fork_message(msgs, id, between("u-2", "u-3", 9)).index, 3u);
}

// 场景:请求没带位置(别的客户端),而 id 对应好几条。
// 期望:取最后一条 —— 离用户正在看的末尾最近,不会一下退回到会话开头。
TEST(ForkHandler, RepeatedIdWithoutPositionTakesTheLast) {
    const auto msgs = three_completed_turns();
    EXPECT_EQ(locate_fork_message(msgs, compute_message_id(msgs[1]), std::nullopt).index, 5u);
}

// 场景:页面里的位置和记录对不上(用户消息已不在、顺序反了、那一轮里没有这条)。
// 期望:有好几条相同 id 时报告有歧义,不猜;只有一条时没有歧义,照样能分叉。
TEST(ForkHandler, MismatchedPositionIsAmbiguousOnlyWhenIdRepeats) {
    const auto msgs = three_completed_turns();
    const auto id = compute_message_id(msgs[1]);
    for (const auto& position : {between("gone", ""), between("u-1", "gone"), between("u-3", "u-1")}) {
        const auto lookup = locate_fork_message(msgs, id, position);
        EXPECT_FALSE(lookup.index.has_value());
        EXPECT_TRUE(lookup.ambiguous);
    }
    const std::vector<ChatMessage> unique = {make_message("user", "q1", "u-1"), make_message("assistant", "only once")};
    const auto lookup = locate_fork_message(unique, compute_message_id(unique[1]), between("gone", ""));
    EXPECT_EQ(lookup.index, 1u);
    EXPECT_FALSE(lookup.ambiguous);
}

// 场景:记录里有一条界面不显示的 is_meta 记录,角色和正文与回复相同。
// 期望:跳过它,否则从后往前数会差一条。
TEST(ForkHandler, HiddenMetaRecordsAreNotForkTargets) {
    std::vector<ChatMessage> msgs = {make_message("user", "q1", "u-1"),
        make_message("assistant", "ok"), make_message("assistant", "ok")};
    msgs[2].is_meta = true;
    const auto id = compute_message_id(msgs[1]);
    EXPECT_EQ(locate_fork_message(msgs, id, between("u-1", "")).index, 1u);
    EXPECT_EQ(locate_fork_message(msgs, id, std::nullopt).index, 1u);
}

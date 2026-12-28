#ifdef ACECODE_ENABLE_MOBILE_REMOTE
#include "daemon/mobile/present.hpp"
#include "agent/turn/active_turn_gate.hpp"
#include "utils/abort_signal.hpp"
#include <gtest/gtest.h>

namespace acecode::daemon {
TEST(MobileSessionBridge, DelayedStopCannotCancelReplacement) {
    std::atomic<bool> busy{true}, interrupted{false};
    AbortSignal abort;
    agent::ActiveTurnGate turn(busy,abort,interrupted);
    turn.begin("first");
    EXPECT_TRUE(turn.stop("first"));
    EXPECT_TRUE(abort.raw().load());
    turn.close_and_discard();
    abort.clear();
    turn.begin("second");
    EXPECT_FALSE(turn.stop("first"));
    EXPECT_FALSE(turn.stop(""));
    EXPECT_FALSE(abort.raw().load());
    EXPECT_TRUE(turn.stop("second"));
    EXPECT_TRUE(abort.raw().load());
}

TEST(MobileSessionBridge, ApprovalRequiresKnownCompleteAction) {
    Json input = {{"request_id","one"},{"tool","bash"},{"args",{
        {"command","make test"},{"permission",{{"sandbox","workspace-write"},{"request","use_default"}}}}}};
    EXPECT_EQ(presentation::approval(input,"/project").at("safe"),true);
    input["args"]["truncated"] = true;
    EXPECT_EQ(presentation::approval(input,"/project").at("safe"),false);
    input["args"]["truncated"] = false;
    input["args"]["permission"]["request"] = "future";
    EXPECT_EQ(presentation::approval(input,"/project").at("safe"),false);
    input["tool"] = "other";
    EXPECT_EQ(presentation::approval(input,"/project").at("safe"),false);
}

TEST(MobileSessionBridge, QuestionIdentityAndAllowedLabels) {
    Json input = Json::parse(R"({"request_id":"q","questions":[{"text":"First","id":"1","multiSelect":true,
        "options":[{"label":"One"},{"label":"Two"}]}]})");
    auto row = presentation::question(input);
    Json values = Json::parse(R"({"answers":[{"question_id":"1","selected":["One","Two"],"custom_text":"Three"}]})");
    auto response = presentation::answer(row,values);
    ASSERT_TRUE(response);
    EXPECT_EQ(response->answers.front().selected.size(),2u);
    EXPECT_EQ(response->answers.front().custom_text,"Three");
    values["answers"][0]["selected"] = {"Other"};
    EXPECT_FALSE(presentation::answer(row,values));
    values["answers"][0]["question_id"] = "2";
    EXPECT_FALSE(presentation::answer(row,values));
}

TEST(MobileSessionBridge, SameFileDistinctTurnsAndPartialReview) {
    auto record = Json::parse(R"({"user_message_uuid":"first","complete":true,"files":[
        {"file":"main.cpp","additions":1,"deletions":0,"hunks":[]}],"errors":[]})");
    auto first = presentation::review(record);
    record["user_message_uuid"] = "second";
    record["files"][0]["additions"] = 2;
    record["complete"] = false;
    auto second = presentation::message({{"role","system"},{"metadata",{{"turn_net_diff",record}}}});
    ASSERT_FALSE(first.empty());
    ASSERT_FALSE(second.empty());
    EXPECT_NE(first["id"],second["id"]);
    EXPECT_EQ(first["files"][0]["additions"],1);
    EXPECT_EQ(second["files"][0]["additions"],2);
    EXPECT_EQ(second["complete"],false);
    record["files"] = Json::array();
    record["complete"] = true;
    EXPECT_TRUE(presentation::review(record).at("files").empty());
}
} // namespace acecode::daemon
#endif

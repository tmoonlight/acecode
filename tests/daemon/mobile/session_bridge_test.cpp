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
}

// 触发场景:命令以外的确认请求(改文件、打补丁、计划、MCP 等其它工具)送到手机。
// 期望行为:手机拿到完整内容才可批准;内容超过上限、参数不是对象、带截断标记时不可批准。
// 「本次会话允许」只在电脑上也有这个选项时给:计划没有,bash 要有可记的前缀。
TEST(MobileSessionBridge, FileAndToolRequestsShowTheirWholeContent) {
    const auto show = [](const std::string& tool, const Json& args) {
        return presentation::approval({{"request_id","one"},{"tool",tool},{"args",args}},"/project");
    };
    auto row = show("file_edit",{{"file_path","/project/a.cpp"},{"old_string","one\ntwo\n"},{"new_string","three"}});
    EXPECT_EQ(row.at("safe"),true);
    EXPECT_EQ(row.at("repeatable"),true);
    EXPECT_EQ(row.at("directory"),"/project/a.cpp");
    EXPECT_EQ(row.at("text"),"- one\n- two\n+ three\n");
    EXPECT_EQ(show("file_write",{{"file_path","/project/empty"},{"content",""}}).at("safe"),true);
    EXPECT_EQ(show("apply_patch",{{"input","*** Begin Patch\n*** End Patch"}}).at("style"),"file");
    row = show("ExitPlanMode",{{"plan","1. Read"},{"kind","plan_approval"}});
    EXPECT_EQ(row.at("safe"),true);
    EXPECT_EQ(row.at("repeatable"),false);
    row = show("mcp_tracker_create",{{"title","Bug"},{"permission",{{"auto_review",
        {{"why","denial_limit"},{"reason","outside the project"}}}}}});
    EXPECT_EQ(row.at("safe"),true);
    EXPECT_NE(row.at("note").get<std::string>().find("outside the project"),std::string::npos);
    EXPECT_EQ(row.at("text").get<std::string>().find("auto_review"),std::string::npos);
    EXPECT_EQ(show("file_write",{{"file_path","/project/a"},{"content",std::string(128*1024+1,'x')}}).at("safe"),false);
    EXPECT_EQ(show("file_write",{{"content","no path"}}).at("safe"),false);
    EXPECT_EQ(show("other",{{"truncated",true}}).at("safe"),false);
    EXPECT_EQ(presentation::approval({{"request_id","one"},{"tool","other"},{"args","raw"}},"/project").at("safe"),false);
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

TEST(MobileSessionBridge, ToolRowsSayWhatWasDone) {
    // 触发场景:手机打开历史会话,工具结果带着桌面那份摘要(动词 + 对象)。
    // 期望行为:行标题说清做了什么;失败要标出来;多行命令压成一行且不切坏汉字;没有摘要的旧记录仍显示工具名或「工具输出」。
    const auto title = [](const Json& metadata) {
        return presentation::message({{"id","t"},{"role","tool"},{"content","ok"},{"metadata",metadata}}).at("title").get<std::string>();
    };
    const auto summary = [](const char* verb, const std::string& object) {
        return Json{{"tool_success",true},{"tool_summary",{{"verb",verb},{"object",object}}}};
    };
    EXPECT_EQ(title(summary("Created","hello.py")), "新建 hello.py");
    EXPECT_EQ(title(summary("Ran","cd web\npnpm test")), "运行 cd web pnpm test");
    auto failed = summary("Edited","a.cpp");
    failed["tool_success"] = false;
    EXPECT_EQ(title(failed), "修改 a.cpp 失败");
    std::string wide;
    while (wide.size() < 300) wide += "汉";
    const auto cut = title(summary("Ran",wide));
    EXPECT_LT(cut.size(), 180u);
    EXPECT_NO_THROW(Json(cut).dump());
    EXPECT_EQ(title({{"tool_name","lsp"}}), "lsp");
    EXPECT_EQ(title(Json::object()), "工具输出");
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
    EXPECT_FALSE(presentation::review(record).empty()) << "an incomplete record must still be reported";
    record["complete"] = true;
    EXPECT_TRUE(presentation::review(record).empty());
}
} // namespace acecode::daemon
#endif

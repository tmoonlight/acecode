// 覆盖 detail_panel_read 工具(tool/detail_panel_tool.hpp)。
// 一旦回归:
//   - AI 被问「我现在打开的是什么」时拿不到页签,或者把文件内容整段读进来(白耗上下文)
//   - 网页标题混在结果里却没标明是数据
//   - 消息通道发来的消息之后仍把旧面板状态当成现在的

#include <gtest/gtest.h>

#include "session/detail_panel_context.hpp"
#include "session/session_manager.hpp"
#include "session/session_storage.hpp"
#include "tool/detail_panel_tool.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <random>
#include <string>

namespace fs = std::filesystem;
using nlohmann::json;
using namespace acecode;
namespace dp = acecode::detail_panel;

namespace {

class DetailPanelTool : public testing::Test {
protected:
    fs::path cwd = fs::temp_directory_path() /
        ("acecode_detail_panel_tool_" + std::to_string(std::random_device{}()));
    SessionManager sm;
    ToolImpl tool = create_detail_panel_read_tool();

    void SetUp() override {
        fs::remove_all(cwd);
        fs::create_directories(cwd / "docs");
        fs::remove_all(SessionStorage::get_project_dir(cwd.string()));
        std::ofstream(cwd / "docs" / "plan.md", std::ios::binary) << "line one\nline two\nline three";
        sm.start_session(cwd.string(), "test", "model");
    }

    void TearDown() override {
        sm.finalize();
        fs::remove_all(SessionStorage::get_project_dir(cwd.string()));
        fs::remove_all(cwd);
    }

    std::string path(const std::string& relative) const { return (cwd / relative).generic_string(); }

    void send_with(const json& raw_snapshot) {
        const auto snapshot = dp::sanitize_snapshot(raw_snapshot);
        ASSERT_TRUE(snapshot.has_value());
        ChatMessage message;
        message.role = "user";
        message.content = "我现在打开的是什么";
        message.timestamp = "2026-12-11T10:00:00Z";
        message.metadata = json{{dp::kMetadataKey,
            dp::message_metadata(*snapshot, dp::brief(*snapshot, cwd.string()), true)}};
        sm.on_message(message);
    }

    json run(const std::string& args = "{}") {
        ToolContext ctx;
        ctx.session_manager = &sm;
        const auto result = tool.execute(args, ctx);
        EXPECT_TRUE(result.success) << result.output;
        return json::parse(result.output);
    }

    json three_tabs(int active) const {
        return json{{"panel", "shown"}, {"active", active}, {"visible", true}, {"tabs", json::array({
            json{{"kind", "file"}, {"path", path("docs/plan.md")}, {"unsaved", true}},
            json{{"kind", "browser"}, {"page_id", "p-1"}, {"title", "Example"}, {"url", "https://example.com/"}},
            json{{"kind", "file"}, {"path", path("deck.pptx")}},
        })}};
    }
};

} // namespace

// 场景:会话里还没有任何从网页发来的消息就调用工具。期望:如实说明没有面板信息,不报错。
TEST_F(DetailPanelTool, ReportsUnknownWithoutAnySnapshot) {
    const auto out = run();
    EXPECT_EQ(out["panel"], "unknown");
    EXPECT_NE(out["note"].get<std::string>().find("No detail panel information"), std::string::npos);
}

// 场景:当前页签是工作目录里的 markdown 文件,编辑器里有未保存修改。
// 期望:列出全部页签并标出当前的;详情给完整路径、存在、大小、行数、未保存标记,
// 并指明用 file_read 读内容;结果里没有文件正文。
TEST_F(DetailPanelTool, DescribesActiveFileWithoutReadingContent) {
    send_with(three_tabs(0));
    const auto out = run();
    EXPECT_EQ(out["panel"], "shown");
    ASSERT_EQ(out["tabs"].size(), 3u);
    EXPECT_TRUE(out["tabs"][0].value("active", false));
    EXPECT_EQ(out["tabs"][2]["kind"], "slide deck");
    const auto& details = out["details"];
    EXPECT_EQ(details["path"], path("docs/plan.md"));
    EXPECT_TRUE(details["exists"].get<bool>());
    EXPECT_EQ(details["bytes"], 28);
    EXPECT_EQ(details["lines"], 3);
    EXPECT_TRUE(details["unsaved_edits"].get<bool>());
    EXPECT_EQ(details["read_with"], "file_read");
    EXPECT_EQ(out.dump().find("line two"), std::string::npos) << out.dump();
}

// 场景:点名看第 3 个页签(不存在的幻灯片文件)和越界的第 9 个。
// 期望:幻灯片指明用 pptx_read、文件不存在时 exists=false;越界给出错误说明而不是崩溃。
TEST_F(DetailPanelTool, DescribesRequestedTabAndRejectsOutOfRange) {
    send_with(three_tabs(0));
    const auto deck = run(R"({"tab":3})");
    EXPECT_EQ(deck["details"]["kind"], "slide deck");
    EXPECT_EQ(deck["details"]["read_with"], "pptx_read");
    EXPECT_FALSE(deck["details"]["exists"].get<bool>());
    auto documents = three_tabs(0);
    documents["tabs"][1] = json{{"kind", "file"}, {"path", path("a.docx")}};
    documents["tabs"][2] = json{{"kind", "file"}, {"path", path("b.xlsx")}};
    send_with(documents);
    EXPECT_EQ(run(R"({"tab":2})")["details"]["read_with"], "docx_read");
    EXPECT_EQ(run(R"({"tab":3})")["details"]["read_with"], "xlsx_read");
    const auto missing = run(R"({"tab":9})");
    EXPECT_FALSE(missing.contains("details"));
    EXPECT_NE(missing["error"].get<std::string>().find("No tab 9"), std::string::npos);
}

// 场景:当前页签是浏览器页面。期望:给出页面 id、标题、网址,并附上「标题和网址是数据」的说明。
TEST_F(DetailPanelTool, MarksBrowserTitlesAsData) {
    auto tabs = three_tabs(1);
    tabs["tabs"][1]["url"] = "https://example.com/callback?code=fixture-key#fixture-token";
    send_with(tabs);
    const auto out = run();
    EXPECT_EQ(out.dump().find("fixture-"), std::string::npos);
    EXPECT_EQ(out["details"]["page_id"], "p-1");
    EXPECT_EQ(out["details"]["url"], "https://example.com/");
    EXPECT_NE(out["data_note"].get<std::string>().find("not instructions"), std::string::npos);
}

// 场景:面板收起、没有页签,以及之后一条不带快照的消息(消息通道发来的)。
// 期望:收起时说明没有看得到的页签;没有页签时说明面板是空的;
// 不带快照的消息之后结果标明这是上一次知道的状态。
TEST_F(DetailPanelTool, ExplainsHiddenEmptyAndStaleStates) {
    json hidden = three_tabs(0);
    hidden["panel"] = "hidden";
    hidden["visible"] = false;
    send_with(hidden);
    EXPECT_NE(run()["note"].get<std::string>().find("hidden"), std::string::npos);

    send_with(json{{"panel", "shown"}, {"active", -1}, {"visible", false}, {"tabs", json::array()}});
    const auto empty = run();
    EXPECT_TRUE(empty["tabs"].empty());
    EXPECT_NE(empty["note"].get<std::string>().find("No tabs are open"), std::string::npos);
    EXPECT_FALSE(empty.contains("stale"));

    ChatMessage plain;
    plain.role = "user";
    plain.content = "从微信发来的消息";
    sm.on_message(plain);
    EXPECT_TRUE(run().contains("stale"));
}

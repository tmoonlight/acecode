// 覆盖对话里的 pptx_read / pptx_edit 两个工具,以及它们与网页编辑器共用的存盘入口。
// 指令本身的行为在 tests/slides/deck_edit_test.cpp。
#include "tool/slides_tool.hpp"

#include "ooxml/document_file.hpp"
#include "slides/deck_edit.hpp"
#include "tool/file_read_tool.hpp"
#include "tool/mtime_tracker.hpp"
#include "tool/slides_document.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <random>

namespace fs = std::filesystem;
using namespace acecode;
using nlohmann::json;

namespace {

class SlidesTool : public testing::Test {
protected:
    void SetUp() override {
        root = fs::temp_directory_path() / ("ace-slides-tool-" + std::to_string(std::random_device{}()));
        fs::create_directories(root);
        deck = root / path_from_utf8("汇报.pptx");
        fs::copy_file(fs::path(__FILE__).parent_path().parent_path() / "fixtures/slides/features.pptx", deck);
        original = read(deck);
        context.cwd = path_to_utf8(root);
        context.session_id = "main";
    }
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
    static std::string read(const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    ToolResult edit_at(const json& edits, const std::string& revision, const std::string& path = "汇报.pptx") {
        json args{{"file_path", path}, {"edits", edits}};
        if (!revision.empty()) args["revision"] = revision;
        return create_pptx_edit_tool().execute(args.dump(), context);
    }
    ToolResult run_read(const json& arguments) { return create_pptx_read_tool().execute(arguments.dump(), context); }
    static std::string revision_of(const ToolResult& result) {
        const std::string prefix = "revision: ";
        const auto start = result.output.find(prefix);
        if (start == std::string::npos) return {};
        const auto at = start + prefix.size();
        return result.output.substr(at, result.output.find('\n', at) - at);
    }
    ToolResult run_edit(const json& edits) {
        const auto opened = run_read({{"file_path", "汇报.pptx"}});
        if (!opened.success) return opened;
        return edit_at(edits, revision_of(opened));
    }
    // 通过与详情页共用的写入入口保存，不经过对话工具的会话记录。
    SlidesUpdate editor_save(const json& edits) {
        SlidesUpdateRequest request;
        request.path = path_to_utf8(deck);
        request.expected_revision = sha256_hex(read(deck));
        request.change = [&edits](const std::string& bytes, std::string& error) -> std::optional<std::string> {
            auto package = slides::PptxPackage::open(bytes, &error);
            if (!package || !slides::apply_deck_edits(*package, edits, {}).ok) return std::nullopt;
            return package->save(&error);
        };
        return update_slides_file(request);
    }

    fs::path root;
    fs::path deck;
    std::string original;
    ToolContext context;
};

json new_title(const std::string& text) {
    return {{{"action", "set_text"}, {"slide", 1}, {"shape", 2}, {"text", text}}};
}

} // namespace

// 场景:用会话目录下的相对路径读一页。期望:按会话目录找到文件(daemon 自己的当前目录与会话无关),
// 只返回要的那页;工具行有文件名和页数。
TEST_F(SlidesTool, ReadsRequestedSlidesRelativeToTheSession) {
    const auto result = run_read({{"file_path", "汇报.pptx"}, {"slides", "2"}});
    ASSERT_TRUE(result.success) << result.output;
    EXPECT_EQ(revision_of(result), sha256_hex(original).substr(0, 12));
    EXPECT_NE(result.output.find("\nSlide 2"), std::string::npos);
    EXPECT_EQ(result.output.find("\nSlide 1"), std::string::npos);
    ASSERT_TRUE(result.summary);
    EXPECT_EQ(result.summary->verb, "Read");
    EXPECT_EQ(result.summary->metrics.front().second, "1");
}

TEST_F(SlidesTool, RejectsStaleBatchAfterUserSaveEvenWhenTimestampIsUnchanged) {
    const auto before = fs::last_write_time(deck);
    const auto opened = run_read({{"file_path", "汇报.pptx"}, {"slides", "1"}});
    ASSERT_TRUE(opened.success);
    ASSERT_TRUE(editor_save(new_title("用户刚确认的标题")).written);
    fs::last_write_time(deck, before);
    const auto mine = read(deck);
    int checkpoints = 0;
    context.track_file_write_before = [&checkpoints](const std::string&) { ++checkpoints; };
    const json notes = {{{"action", "set_notes"}, {"slide", 2}, {"text", "第二页备注"}}};
    auto stale = notes;
    stale.push_back(new_title("过期的模型输出").front());
    const auto rejected = edit_at(stale, revision_of(opened));
    EXPECT_FALSE(rejected.success);
    EXPECT_NE(rejected.output.find("pptx_read"), std::string::npos);
    EXPECT_TRUE(revision_of(rejected).empty());
    EXPECT_FALSE(edit_at(stale, sha256_hex(mine).substr(0, 12)).success);
    EXPECT_EQ(read(deck), mine);
    EXPECT_EQ(checkpoints, 0);

    const auto latest = run_read({{"file_path", "汇报.pptx"}});
    EXPECT_NE(latest.output.find("用户刚确认的标题"), std::string::npos);
    EXPECT_FALSE(edit_at(stale, revision_of(opened)).success);
    ASSERT_TRUE(edit_at(notes, revision_of(latest)).success);
    EXPECT_EQ(checkpoints, 1);
    const auto final = run_read({{"file_path", "汇报.pptx"}});
    EXPECT_NE(final.output.find("用户刚确认的标题"), std::string::npos);
    EXPECT_NE(final.output.find("第二页备注"), std::string::npos);
}

TEST_F(SlidesTool, RequiresSuccessfulReadInThisSessionForThisFile) {
    const auto title = new_title("过期修改");
    const auto revision = sha256_hex(original).substr(0, 12);
    const json args{{"file_path", "汇报.pptx"}};
    EXPECT_FALSE(edit_at(title, revision).success);
    EXPECT_FALSE(run_read({{"file_path", "汇报.pptx"}, {"slides", "9"}}).success);
    EXPECT_FALSE(edit_at(title, revision).success);
    {
        MtimeTracker::DetachedReadScope detached;
        ASSERT_TRUE(run_read(args).success);
    }
    EXPECT_FALSE(edit_at(title, revision).success);
    ASSERT_TRUE(run_read(args).success);
    fs::copy_file(deck, root / "copy.pptx");
    EXPECT_FALSE(edit_at(title, revision, "copy.pptx").success);
    EXPECT_FALSE(edit_at(title, "").success);
    EXPECT_FALSE(edit_at(title, revision.substr(0, 5)).success);
    context.parent_session_id = context.session_id;
    context.session_id = "child";
    EXPECT_FALSE(edit_at(title, revision).success);
    EXPECT_EQ(read(deck), original);
}

TEST_F(SlidesTool, OnlyTheWriterCanContinueWithItsNewRevision) {
    const json args{{"file_path", "汇报.pptx"}};
    const auto first = revision_of(run_read(args));
    context.session_id = "other";
    ASSERT_TRUE(run_read(args).success);
    fs::last_write_time(deck, fs::last_write_time(deck) + std::chrono::seconds(2));
    const auto result = edit_at(new_title("第一版"), first);
    ASSERT_TRUE(result.success) << result.output;
    const auto second = revision_of(result);
    EXPECT_EQ(second, sha256_hex(read(deck)).substr(0, 12));
    context.session_id = "main";
    EXPECT_FALSE(edit_at(new_title("旧指令"), first).success);
    EXPECT_FALSE(edit_at(new_title("借用版本"), second).success);
    context.session_id = "other";
    EXPECT_FALSE(edit_at(new_title("旧指令"), first).success);
    EXPECT_TRUE(edit_at(new_title("第二版"), second).success);
}

TEST_F(SlidesTool, ConcurrentEditsBasedOnOneRevisionHaveOneWinner) {
    const json args{{"file_path", "汇报.pptx"}};
    const auto revision = revision_of(run_read(args));
    ASSERT_FALSE(revision.empty());
    context.session_id = "other";
    ASSERT_EQ(revision_of(run_read(args)), revision);

    std::promise<void> start;
    const auto write = [ready = start.get_future().share(), cwd = context.cwd, revision](const std::string& session) {
        ToolContext ctx;
        ctx.cwd = cwd;
        ctx.session_id = session;
        const json request{{"file_path", "汇报.pptx"}, {"revision", revision}, {"edits", new_title(session)}};
        if (ready.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
            return ToolResult{"test start timed out", false};
        }
        return create_pptx_edit_tool().execute(request.dump(), ctx);
    };
    auto first = std::async(std::launch::async, write, "main");
    auto second = std::async(std::launch::async, write, "other");
    start.set_value();
    const auto a = first.get();
    const auto b = second.get();
    ASSERT_NE(a.success, b.success) << a.output << b.output;
    EXPECT_NE((a.success ? b : a).output.find("pptx_read"), std::string::npos);
    EXPECT_EQ(revision_of(a.success ? a : b), sha256_hex(read(deck)).substr(0, 12));
}

TEST_F(SlidesTool, RejectsOldPageNumbersAndChangesToNotesAlone) {
    for (const auto& change : {json{{"action", "move_slide"}, {"slide", 1}, {"to", 3}},
                               json{{"action", "set_notes"}, {"slide", 1}, {"text", "我的备注"}}}) {
        const auto revision = revision_of(run_read({{"file_path", "汇报.pptx"}}));
        ASSERT_TRUE(editor_save(json::array({change})).written);
        const auto saved = read(deck);
        const auto result = edit_at({{{"action", "delete_slide"}, {"slide", 1}}}, revision);
        EXPECT_FALSE(result.success);
        EXPECT_EQ(read(deck), saved);
    }
}

TEST_F(SlidesTool, ExternalReplacementDuringCheckpointWins) {
    const auto other = read(fs::path(__FILE__).parent_path().parent_path() / "fixtures/slides/playback.pptx");
    ASSERT_FALSE(other.empty());
    context.track_file_write_before = [&other](const std::string& path) {
        std::ofstream(path_from_utf8(path), std::ios::binary) << other;
    };
    const auto result = run_edit(new_title("推理期间已过时"));
    EXPECT_FALSE(result.success);
    EXPECT_NE(result.output.find("pptx_read"), std::string::npos);
    EXPECT_EQ(read(deck), other);
    EXPECT_EQ(std::distance(fs::directory_iterator(root), fs::directory_iterator{}), 1);
}

// 场景:页码写法各种形式。期望:列表和区间都认;超出范围、倒着写、不是数字的都拒绝,而不是悄悄读成别的页。
TEST(SlidesToolRange, AcceptsListsAndRejectsNonsense) {
    using Pages = std::vector<std::size_t>;
    EXPECT_EQ(parse_slide_range("", 6), Pages{});
    EXPECT_EQ(parse_slide_range(" 2, 4 - 6 ", 6), (Pages{1, 3, 4, 5}));
    for (const auto* text : {"0", "7", "5-3", "a", "2,", "1 2", "99999999999999999999"}) {
        EXPECT_FALSE(parse_slide_range(text, 6)) << text;
    }
}

// 场景:改一处文字。期望:先存检查点再写盘;检查点看到的是改之前的内容;/rewind 用它能逐字节还原。
TEST_F(SlidesTool, SavesACheckpointBeforeWriting) {
    std::string seen;
    std::string seen_path;
    context.track_file_write_before = [this, &seen, &seen_path](const std::string& path) {
        seen_path = path;
        seen = read(deck);
    };
    const auto result = run_edit(new_title("新的标题"));
    ASSERT_TRUE(result.success) << result.output;
    EXPECT_EQ(path_from_utf8(seen_path), deck);
    EXPECT_EQ(seen, original);
    EXPECT_NE(read(deck), original);
    EXPECT_NE(run_read({{"file_path", "汇报.pptx"}, {"slides", "1"}}).output.find("| 新的标题"), std::string::npos);
    ASSERT_TRUE(result.summary);
    EXPECT_EQ(result.summary->verb, "Edited");
}

TEST_F(SlidesTool, SavingPreservesExistingSiblingFiles) {
    auto sibling = deck;
    sibling += ".tmp";
    std::ofstream(sibling, std::ios::binary) << "unrelated work";
    ASSERT_TRUE(run_edit(new_title("Saved title")).success);
    EXPECT_EQ(read(sibling), "unrelated work");
    EXPECT_EQ(std::distance(fs::directory_iterator(root), fs::directory_iterator{}), 2);
}

TEST_F(SlidesTool, CreationPreservesAFileThatAppearsAfterTheCheck) {
    const auto target = root / "new.pptx";
    const auto result = create_document_file(path_to_utf8(target), original, [&] {
        std::ofstream(target, std::ios::binary) << "concurrent document";
    });
    EXPECT_EQ(result.status, SlidesUpdate::Status::Conflict);
    EXPECT_EQ(read(target), "concurrent document");
    EXPECT_EQ(std::distance(fs::directory_iterator(root), fs::directory_iterator{}), 2);
}

TEST_F(SlidesTool, FailedReplacementOnlyCleansItsOwnStagingFile) {
    const auto blocked = root / "occupied.pptx";
    ASSERT_TRUE(fs::create_directory(blocked));
    const auto sibling = root / "occupied.pptx.tmp";
    std::ofstream(sibling, std::ios::binary) << "keep this file";
    EXPECT_TRUE(ooxml::write_document_file(path_to_utf8(blocked), original, ooxml::DocumentFileMode::Replace));
    EXPECT_TRUE(fs::is_directory(blocked));
    EXPECT_EQ(read(sibling), "keep this file");
    EXPECT_EQ(std::distance(fs::directory_iterator(root), fs::directory_iterator{}), 3);
}

// 场景:第二条指令做不了。期望:文件逐字节不变、不存检查点、没有临时文件残留;错误说清是哪一条。
TEST_F(SlidesTool, AFailedEditLeavesTheFileAlone) {
    int checkpoints = 0;
    context.track_file_write_before = [&checkpoints](const std::string&) { ++checkpoints; };
    auto edits = new_title("新的标题");
    edits.push_back({{"action", "delete_slide"}, {"slide", 60}});
    const auto result = run_edit(edits);
    EXPECT_FALSE(result.success);
    EXPECT_NE(result.output.find("edit 2: there is no slide 60"), std::string::npos) << result.output;
    EXPECT_NE(result.output.find("Nothing was changed"), std::string::npos);
    EXPECT_EQ(read(deck), original);
    EXPECT_EQ(checkpoints, 0);
    EXPECT_EQ(std::distance(fs::directory_iterator(root), fs::directory_iterator{}), 1);
}

// 场景:改成和原来一样的内容。期望:不写盘,也不存检查点,文件修改时间不变。
TEST_F(SlidesTool, WritingTheSameTextDoesNotTouchTheFile) {
    const auto before = fs::last_write_time(deck);
    const auto result = run_edit(new_title("2026 年第四季度经营回顾"));
    ASSERT_TRUE(result.success) << result.output;
    EXPECT_NE(result.output.find("nothing was written"), std::string::npos) << result.output;
    EXPECT_EQ(read(deck), original);
    EXPECT_EQ(fs::last_write_time(deck), before);
}

// 场景:从零做一份新的;再对同一个文件名新建;新建时有一条指令不行。
// 期望:做好才落盘,检查点在写之前触发(那时还没有文件,还原就是删掉);已有的文件绝不覆盖;
// 失败不留下半成品;工具行写「Created」,这样会进会话的产物列表。
TEST_F(SlidesTool, MakesANewDeckWithoutEverOverwriting) {
    const auto made = root / path_from_utf8("年终.pptx");
    bool existed_at_checkpoint = true;
    context.track_file_write_before = [&made, &existed_at_checkpoint](const std::string&) { existed_at_checkpoint = fs::exists(made); };
    const auto create = [this](const std::string& theme, const json& edits) {
        return create_pptx_edit_tool().execute(json{{"file_path", "年终.pptx"}, {"create", theme}, {"edits", edits}}.dump(), context);
    };
    auto broken = new_title("年终汇报");
    broken.push_back({{"action", "delete_slide"}, {"slide", 60}});
    EXPECT_FALSE(create("dark", broken).success);
    EXPECT_FALSE(create("pink", new_title("年终汇报")).success);
    EXPECT_FALSE(fs::exists(made));

    const auto result = create("dark", new_title("年终汇报"));
    ASSERT_TRUE(result.success) << result.output;
    EXPECT_FALSE(existed_at_checkpoint);
    ASSERT_TRUE(result.summary);
    EXPECT_EQ(result.summary->verb, "Created");
    EXPECT_EQ(revision_of(result), sha256_hex(read(made)).substr(0, 12));
    ASSERT_TRUE(edit_at({{{"action", "set_notes"}, {"slide", 1}, {"text", "接着写"}}},
                        revision_of(result), "年终.pptx").success);
    EXPECT_NE(run_read({{"file_path", "年终.pptx"}}).output.find("| 年终汇报"), std::string::npos);

    const auto kept = read(made);
    const auto again = create("plain", new_title("盖掉它"));
    EXPECT_FALSE(again.success);
    EXPECT_NE(again.output.find("already exists"), std::string::npos) << again.output;
    EXPECT_EQ(read(made), kept);
    EXPECT_EQ(std::distance(fs::directory_iterator(root), fs::directory_iterator{}), 2);
}

// 场景:路径不对、不是 pptx、内容不是 pptx、缺 edits。期望:都是说得清原因的错误,不抛异常。
TEST_F(SlidesTool, ReportsUnusableInput) {
    std::ofstream(root / "notes.txt") << "hello";
    std::ofstream(root / "broken.pptx") << "hello";
    EXPECT_NE(edit_at(new_title("x"), "", "missing.pptx").output.find("File not found"), std::string::npos);
    EXPECT_NE(edit_at(new_title("x"), "", "notes.txt").output.find("Only .pptx"), std::string::npos);
    EXPECT_NE(edit_at(new_title("x"), "", "broken.pptx").output.find("pptx_read"), std::string::npos);
    EXPECT_NE(run_read({{"file_path", "broken.pptx"}}).output.find("cannot be read as a presentation"), std::string::npos);
    EXPECT_NE(run_edit(nullptr).output.find("edits must be a non-empty list"), std::string::npos);
    EXPECT_NE(run_read({{"file_path", "汇报.pptx"}, {"slides", "9"}}).output.find("from 1 to 6"), std::string::npos);
}

// 场景:模型用普通读文件工具去读 pptx。期望:错误里告诉它该用哪个工具,省掉一轮瞎试。
TEST_F(SlidesTool, PlainFileReadPointsToTheRightTool) {
    const auto result = create_file_read_tool().execute(json{{"file_path", path_to_utf8(deck)}}.dump(), context);
    EXPECT_FALSE(result.success);
    EXPECT_NE(result.output.find("pptx_read"), std::string::npos) << result.output;
}

// 场景:网页编辑器带着旧版本号来存,期间对话里的工具刚改过文件。期望:判为冲突,工具写的内容不会被盖掉。
TEST_F(SlidesTool, AStaleEditorSaveNeverOverwritesTheToolsChange) {
    const auto opened = sha256_hex(original);
    ASSERT_TRUE(run_edit(new_title("工具改的")).success);
    const auto after_tool = read(deck);
    SlidesUpdateRequest save;
    save.path = path_to_utf8(deck);
    save.expected_revision = opened;
    save.change = [this](const std::string&, std::string&) { return std::optional<std::string>(original); };
    const auto result = update_slides_file(save);
    EXPECT_EQ(result.status, SlidesUpdate::Status::Conflict);
    EXPECT_EQ(result.revision, sha256_hex(after_tool));
    EXPECT_EQ(read(deck), after_tool);
}

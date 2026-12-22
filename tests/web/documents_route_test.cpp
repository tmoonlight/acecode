// 覆盖 /api/documents/*(src/apps/web/routes/routes_documents.cpp):Word 和 Excel 预览读内容、问版本号、取段落清单。
// 一旦回归:
//   - 预览里选中的段落编号与 docx_edit 用的编号不是同一套,AI 改到别的段落
//   - 只读的地方显示成能改,或工作区外的文件被当成能改
//   - 文件变了版本号不变,预览停在旧内容
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <asio.hpp>
#include <gtest/gtest.h>
#include <cpr/cpr.h>

#include "desktop/daemon_supervisor.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "test_support/documents_fixture.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "platform/user_name.hpp"
#include "utils/joining_thread.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"
#include "web/server.hpp"

#include <filesystem>
#include <fstream>

using namespace acecode;
using nlohmann::json;
using namespace std::chrono_literals;

namespace {

class DocumentsHttp : public testing::Test {
protected:
    acecode_test::MemoryTestHome home{"documents-http"};
    std::string cwd = home.workspace_cwd("main");
    AppConfig config;
    ToolExecutor tools;
    std::unique_ptr<SessionRegistry> registry;
    std::unique_ptr<LocalSessionClient> client;
    std::unique_ptr<web::WebServer> server;
    JoiningThread worker;

    void start(bool desktop_managed) {
        config.web.bind = "127.0.0.1";
        config.web.port = desktop::pick_free_loopback_port();
        SessionRegistryDeps registry_deps;
        registry_deps.cwd = cwd;
        registry_deps.tools = &tools;
        registry_deps.config = &config;
        registry = std::make_unique<SessionRegistry>(std::move(registry_deps));
        client = std::make_unique<LocalSessionClient>(*registry);
        web::WebServerDeps deps;
        deps.web_cfg = &config.web;
        deps.app_config = &config;
        deps.cwd = cwd;
        deps.config_path = (home.root() / "config.json").string();
        deps.sync_model_reasoning = false;
        deps.token = "documents-fixture";
        deps.desktop_managed = desktop_managed;
        deps.session_client = client.get();
        deps.session_registry = registry.get();
        server = std::make_unique<web::WebServer>(std::move(deps));
        worker = JoiningThread([server = server.get()] { server->run(); });
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (cpr::Get(cpr::Url{url("health")}, cpr::Timeout{200}).status_code == 200) return;
            std::this_thread::sleep_for(10ms);
        }
        FAIL() << "documents fixture did not start";
    }

    void TearDown() override {
        if (server) server->stop();
        worker.join();
        server.reset();
        client.reset();
        registry.reset();
    }

    std::string url(const std::string& path) const {
        return "http://127.0.0.1:" + std::to_string(config.web.port) + "/api/" + path;
    }

    cpr::Response get(const std::string& what, const std::string& path, const std::string& root = {}) const {
        return cpr::Get(cpr::Url{url("documents/" + what)}, cpr::Parameters{{"cwd", root.empty() ? cwd : root}, {"path", path}});
    }

    cpr::Response post(const std::string& what, json body, const std::string& root = {}) const {
        body["cwd"] = root.empty() ? cwd : root;
        return cpr::Post(cpr::Url{url("documents/" + what)}, cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()});
    }

    static std::string bytes_of(const std::filesystem::path& path) { return acecode_test::documents::read_bytes(path); }

    static void write(const std::filesystem::path& path, const std::string& bytes) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary) << bytes;
    }

    std::filesystem::path root() const { return path_from_utf8(cwd); }
};

} // namespace

// 场景:打开工作区里的 .docx。期望:给的副本里每段都有带编号的书签,数量与段落清单一致;清单的编号、文字与 docx_read 同一份;
// 三个接口报告的版本号相同,而且说的是磁盘上的文件,不是副本。
TEST_F(DocumentsHttp, WordPreviewCopyAndOutlineShareNumbers) {
    start(true);
    write(root() / path_from_utf8("报告.docx"), acecode_test::documents::fixture("features.docx"));
    const auto file = get("document", "报告.docx");
    ASSERT_EQ(file.status_code, 200) << file.text;
    const auto prefix = file.header.at("X-Document-Paragraph-Prefix");
    ASSERT_FALSE(prefix.empty());
    const auto revision = file.header.at("X-Document-Revision");
    EXPECT_EQ(json::parse(get("revision", "报告.docx").text)["revision"], revision);
    const auto outline = json::parse(get("outline", "报告.docx").text);
    EXPECT_EQ(outline["revision"], revision);

    const auto package = documents::open_word(file.text, nullptr);
    ASSERT_TRUE(package);
    const auto body = package->read("word/document.xml");
    ASSERT_TRUE(body);
    const auto& paragraphs = outline["paragraphs"];
    ASSERT_GT(paragraphs.size(), 20u);
    EXPECT_EQ(paragraphs[4]["n"], 5);
    EXPECT_NE(paragraphs[4]["text"].get<std::string>().find("1200"), std::string::npos);
    for (std::size_t n = 1; n <= paragraphs.size(); ++n) {
        EXPECT_NE(body->find("\"" + prefix + std::to_string(n) + "\""), std::string::npos) << "paragraph " << n;
    }
    EXPECT_EQ(body->find("\"" + prefix + std::to_string(paragraphs.size() + 1) + "\""), std::string::npos);
}

// 场景:打开 .xlsx。期望:原样给出文件本身,没有段落编号;表格没有段落清单。
TEST_F(DocumentsHttp, SheetIsServedUnchanged) {
    start(true);
    const auto bytes = acecode_test::documents::fixture("features.xlsx");
    write(root() / "book.xlsx", bytes);
    const auto file = get("document", "book.xlsx");
    ASSERT_EQ(file.status_code, 200) << file.text;
    EXPECT_EQ(file.text, bytes);
    EXPECT_EQ(file.header.at("X-Document-Editable"), "1");
    EXPECT_TRUE(file.header.at("X-Document-Paragraph-Prefix").empty());
    EXPECT_EQ(get("outline", "book.xlsx").status_code, 415);
}

// 场景:文件被别的程序改掉。期望:版本号跟着变,预览据此换内容。
TEST_F(DocumentsHttp, RevisionFollowsTheFile) {
    start(false);
    const auto path = root() / "book.xlsx";
    auto bytes = acecode_test::documents::fixture("features.xlsx");
    write(path, bytes);
    const auto before = json::parse(get("revision", "book.xlsx").text)["revision"];
    write(path, bytes + "x"); // 大小变了就算变了
    EXPECT_NE(json::parse(get("revision", "book.xlsx").text)["revision"], before);
}

// 场景:哪里能改。期望:桌面版的 daemon 里工作区内的文件能改;工作区以外的文件、普通浏览器用的 daemon 都只读,但照样能看。
TEST_F(DocumentsHttp, OnlyDesktopWorkspaceFilesAreEditable) {
    start(true);
    const auto outside = home.root() / "outside";
    const auto bytes = acecode_test::documents::fixture("features.docx");
    write(root() / "in.docx", bytes);
    write(outside / "out.docx", bytes);
    EXPECT_EQ(get("document", "in.docx").header.at("X-Document-Editable"), "1");
    const auto file = get("document", "out.docx", path_to_utf8(outside));
    ASSERT_EQ(file.status_code, 200) << file.text;
    EXPECT_EQ(file.header.at("X-Document-Editable"), "0");
    // 从工作区里用绝对路径指到外面也一样。
    EXPECT_EQ(get("document", path_to_utf8(outside / "out.docx")).header.at("X-Document-Editable"), "0");
}

TEST_F(DocumentsHttp, BrowserDaemonIsReadOnly) {
    start(false);
    write(root() / "in.docx", acecode_test::documents::fixture("features.docx"));
    EXPECT_EQ(get("document", "in.docx").header.at("X-Document-Editable"), "0");
}

// 场景:打不开的东西。期望:每种都有各自的回答,页面据此显示「不存在」「设了密码」「不支持」;
// 损坏的 .docx 照原样给出、不带编号,由页面自己判断能不能画。
TEST_F(DocumentsHttp, RefusalsNameTheReason) {
    start(true);
    write(root() / "legacy.docx", std::string("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) + std::string(600, '\0'));
    write(root() / "broken.docx", "PK\x03\x04 not a package");
    write(root() / "note.txt", "text");
    const auto reason = [](const cpr::Response& response) { return json::parse(response.text)["error"].get<std::string>(); };

    for (const std::string what : {"document", "revision", "outline", "comments"}) {
        EXPECT_EQ(get(what, "gone.docx").status_code, 404) << what;
        EXPECT_EQ(reason(get(what, "gone.docx")), "not found") << what;
        EXPECT_EQ(get(what, "note.txt").status_code, 415) << what;
        EXPECT_EQ(cpr::Get(cpr::Url{url("documents/" + what)}).status_code, 400) << what;
    }
    const auto legacy = get("document", "legacy.docx");
    EXPECT_EQ(legacy.status_code, 415);
    EXPECT_EQ(json::parse(legacy.text)["detail"], "encrypted or legacy file");
    const auto broken = get("document", "broken.docx");
    EXPECT_EQ(broken.status_code, 200);
    EXPECT_TRUE(broken.header.at("X-Document-Paragraph-Prefix").empty());
    EXPECT_EQ(get("outline", "broken.docx").status_code, 422);
}

// 场景:用户在预览里给 Word 加一条批注、回复,撤销两次,再重做。
// 期望:署的是系统账户的名字,不是 ACECode;每一步都存进文件;撤销两次后逐字节回到原来;能不能撤销、重做随之变化。
TEST_F(DocumentsHttp, CommentsAreSignedByTheUserAndCanBeUndone) {
    start(true);
    const auto path = root() / "in.docx";
    const auto source = acecode_test::documents::fixture("features.docx");
    write(path, source);
    const auto listed = json::parse(get("comments", "in.docx").text);
    EXPECT_EQ(listed["undo"], false);
    const auto count = listed["comments"].size();
    ASSERT_GT(count, 0u);

    const auto added = post("edit", {{"path", "in.docx"}, {"revision", listed["revision"]}, {"edits", {{{"action", "add_comment"}, {"paragraph", 27}, {"text", "请核对"}}}}});
    ASSERT_EQ(added.status_code, 200) << added.text;
    const auto saved = json::parse(added.text);
    EXPECT_EQ(saved["base"], listed["revision"]);
    EXPECT_EQ(saved["comments_only"], true);
    EXPECT_EQ(saved["undo"], true);
    EXPECT_EQ(saved["redo"], false);
    EXPECT_EQ(saved["revision"], sha256_hex(bytes_of(path)));
    const auto now = json::parse(get("comments", "in.docx").text);
    ASSERT_EQ(now["comments"].size(), count + 1);
    const auto mine = now["comments"].back();
    EXPECT_EQ(mine["messages"][0]["author"], system_user_name());
    EXPECT_EQ(mine["place"], "paragraph 27");
    const auto once = bytes_of(path);
    const auto reply = post("edit", {{"path", "in.docx"}, {"revision", now["revision"]}, {"edits", {{{"action", "reply_comment"}, {"comment", mine["id"]}, {"text", "好"}}}}});
    ASSERT_EQ(reply.status_code, 200) << reply.text;

    EXPECT_EQ(json::parse(post("undo", {{"path", "in.docx"}}).text)["redo"], true);
    EXPECT_EQ(bytes_of(path), once);
    EXPECT_EQ(json::parse(post("undo", {{"path", "in.docx"}}).text)["undo"], false);
    EXPECT_EQ(bytes_of(path), source);
    EXPECT_EQ(post("undo", {{"path", "in.docx"}}).status_code, 409);
    ASSERT_EQ(post("undo", {{"path", "in.docx"}, {"redo", true}}).status_code, 200);
    EXPECT_EQ(bytes_of(path), once);
}

// 场景:用户加了批注之后,AI 又改了另一段;以及 AI 在用户那条批注下回复过。
// 期望:前一种撤销只去掉批注、留着 AI 的修改;后一种 409「changed since」,文件一个字节不变。
// 回归:整份写回旧内容会把 AI 的修改抹掉。
TEST_F(DocumentsHttp, UndoKeepsWhatOthersChanged) {
    start(true);
    const auto path = root() / "in.docx";
    write(path, acecode_test::documents::fixture("features.docx"));
    const auto add = [&] {
        const auto listed = json::parse(get("comments", "in.docx").text);
        const auto done = post("edit", {{"path", "in.docx"}, {"revision", listed["revision"]}, {"edits", {{{"action", "add_comment"}, {"paragraph", 27}, {"text", "请核对"}}}}});
        ASSERT_EQ(done.status_code, 200) << done.text;
    };
    const auto by_ai = [&](const json& edit) { write(path, acecode_test::documents::edit_word(bytes_of(path), edit).bytes); };
    add();
    by_ai({{"action", "set_text"}, {"paragraph", 4}, {"text", "AI 改的"}});
    const auto undone = post("undo", {{"path", "in.docx"}});
    ASSERT_EQ(undone.status_code, 200) << undone.text;
    EXPECT_EQ(undone.text.find("请核对"), std::string::npos);
    EXPECT_EQ(get("comments", "in.docx").text.find("请核对"), std::string::npos);
    EXPECT_NE(acecode_test::documents::word_text(bytes_of(path), 4, 4).find("AI 改的"), std::string::npos);

    add();
    by_ai({{"action", "reply_comment"}, {"comment", json::parse(get("comments", "in.docx").text)["comments"].back()["id"]}, {"text", "已核对"}});
    const auto before = bytes_of(path);
    const auto refused = post("undo", {{"path", "in.docx"}});
    EXPECT_EQ(refused.status_code, 409);
    EXPECT_EQ(json::parse(refused.text)["error"], "changed since");
    EXPECT_EQ(bytes_of(path), before);
}

// 场景:版本过期、位置找不到、不能改的地方。期望:各有各的状态码,文件都不变。
TEST_F(DocumentsHttp, RefusesEditsItCannotMake) {
    start(true);
    const auto bytes = acecode_test::documents::fixture("features.xlsx");
    write(root() / "book.xlsx", bytes);
    const auto outside = home.root() / "outside";
    write(outside / "book.xlsx", bytes);
    const auto send = [&](const std::string& revision, const json& edit, const std::string& where = {}) {
        return post("edit", {{"path", "book.xlsx"}, {"revision", revision}, {"edits", json::array({edit})}}, where);
    };
    const json comment{{"action", "add_comment"}, {"sheet", "销售"}, {"cell", "D9"}, {"text", "?"}};
    EXPECT_EQ(send("000000000000", comment).status_code, 409);
    const auto revision = sha256_hex(bytes);
    const auto taken = send(revision, {{"action", "add_comment"}, {"sheet", "销售"}, {"cell", "B4"}, {"text", "?"}});
    EXPECT_EQ(taken.status_code, 422);
    EXPECT_NE(json::parse(taken.text)["detail"].get<std::string>().find("already has a comment"), std::string::npos);
    EXPECT_EQ(send(revision, comment, path_to_utf8(outside)).status_code, 403);
    EXPECT_EQ(post("undo", {{"path", "book.xlsx"}}, path_to_utf8(outside)).status_code, 403);
    EXPECT_EQ(post("edit", {{"path", "book.xlsx"}}).status_code, 400);
    EXPECT_EQ(bytes_of(root() / "book.xlsx"), bytes);
    EXPECT_EQ(send(revision, comment).status_code, 200);
}

// 场景:普通浏览器用的 daemon。期望:批注能看,不能改。
TEST_F(DocumentsHttp, BrowserDaemonCannotEdit) {
    start(false);
    const auto bytes = acecode_test::documents::fixture("features.docx");
    write(root() / "in.docx", bytes);
    EXPECT_EQ(get("comments", "in.docx").status_code, 200);
    EXPECT_EQ(post("edit", {{"path", "in.docx"}, {"revision", sha256_hex(bytes)}, {"edits", json::array()}}).status_code, 403);
}

// 场景:超过 20 MB 的文件。期望:不读进内存,回答里带大小。
TEST_F(DocumentsHttp, RefusesFilesTooLargeToShow) {
    start(true);
    const auto path = root() / "big.xlsx";
    write(path, "PK");
    std::filesystem::resize_file(path, 21ull * 1024 * 1024);
    const auto response = get("document", "big.xlsx");
    EXPECT_EQ(response.status_code, 413);
    EXPECT_EQ(json::parse(response.text)["size"], 21 * 1024 * 1024);
}

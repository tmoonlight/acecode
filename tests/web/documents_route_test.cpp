// 覆盖 /api/documents/*(src/apps/web/routes/routes_documents.cpp):Word 和 Excel 预览读内容、问版本号、取段落清单;
// 以及 /api/slides/* 边存边读的那一部分(routes_slides.cpp),读文件的规矩三种格式是同一套。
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
#include "test_support/utils/file_replacement.hpp"
#include "utils/joining_thread.hpp"
#include "utils/sha256.hpp"
#include "utils/utf8_path.hpp"
#include "web/server.hpp"

#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <vector>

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

    // 两条线程各自不停地读 reads 里的一个地址,同时连着存 40 次(40 次是为了让两边真的撞上)。
    // 每次存盘都要成功;返回所有读失败的回答,一次都没失败就是空的。edit 给出第几次存盘要做的修改。
    // 每条线程一直用同一个连接,与浏览器一样;每次新开连接的话,重复跑一两百遍会用光本机的临时端口,失败与读写无关。
    std::string read_while_saving(const std::string& path, const std::array<std::string, 2>& reads,
                                  const std::string& save_to, const std::function<json(int)>& edit) const {
        std::atomic<bool> done{false};
        std::array<std::string, 2> failures;
        {
            std::vector<JoiningThread> readers;
            for (std::size_t i = 0; i < reads.size(); ++i) {
                readers.emplace_back([this, &done, &path, &what = reads[i], &failure = failures[i]] {
                    cpr::Session session;
                    session.SetUrl(cpr::Url{url(what)});
                    session.SetParameters(cpr::Parameters{{"cwd", cwd}, {"path", path}});
                    while (!done) {
                        const auto read = session.Get();
                        if (read.status_code != 200) failure += what + ' ' + std::to_string(read.status_code) + ' ' + read.text + '\n';
                        std::this_thread::sleep_for(5ms);
                    }
                });
            }
            cpr::Session session;
            session.SetUrl(cpr::Url{url(save_to)});
            session.SetHeader(cpr::Header{{"Content-Type", "application/json"}});
            for (int i = 0; i < 40; ++i) {
                const json body{{"cwd", cwd}, {"path", path}, {"revision", sha256_hex(bytes_of(root() / path))}, {"edits", json::array({edit(i)})}};
                session.SetBody(cpr::Body{body.dump()});
                const auto saved = session.Post();
                EXPECT_EQ(saved.status_code, 200) << saved.text;
            }
            done = true;
        }
        return failures[0] + failures[1];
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

    for (const std::string what : {"document", "revision", "outline"}) {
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

// 场景:用户在预览里改两次 Word,撤销两次,再重做。
// 期望:每一步都存进文件;撤销两次后逐字节回到原来;能不能撤销、重做随之变化,重新读内容时也说得对。
TEST_F(DocumentsHttp, EditsCanBeUndone) {
    start(true);
    const auto path = root() / "in.docx";
    const auto source = acecode_test::documents::fixture("features.docx");
    write(path, source);
    const auto outline = [this] { return json::parse(get("outline", "in.docx").text); };
    const auto change = [this](const json& revision, const char* text) {
        return post("edit", {{"path", "in.docx"}, {"revision", revision}, {"edits", {{{"action", "set_text"}, {"paragraph", 27}, {"text", text}}}}});
    };
    const auto opened = outline();
    EXPECT_EQ(opened["undo"], false);
    const auto first = change(opened["revision"], "请核对");
    ASSERT_EQ(first.status_code, 200) << first.text;
    const auto saved = json::parse(first.text);
    EXPECT_EQ(saved["base"], opened["revision"]);
    EXPECT_EQ(saved["undo"], true);
    EXPECT_EQ(saved["redo"], false);
    EXPECT_EQ(saved["revision"], sha256_hex(bytes_of(path)));
    EXPECT_EQ(outline()["undo"], true);
    const auto once = bytes_of(path);
    ASSERT_EQ(change(saved["revision"], "核对过了").status_code, 200);

    EXPECT_EQ(json::parse(post("undo", {{"path", "in.docx"}}).text)["redo"], true);
    EXPECT_EQ(bytes_of(path), once);
    EXPECT_EQ(json::parse(post("undo", {{"path", "in.docx"}}).text)["undo"], false);
    EXPECT_EQ(bytes_of(path), source);
    EXPECT_EQ(outline()["redo"], true);
    EXPECT_EQ(post("undo", {{"path", "in.docx"}}).status_code, 409);
    ASSERT_EQ(post("undo", {{"path", "in.docx"}, {"redo", true}}).status_code, 200);
    EXPECT_EQ(bytes_of(path), once);
}

// 场景:用户改了一段之后,AI 又改了另一段;以及 AI 改了用户改的那一段。
// 期望:前一种撤销只退回用户那段、留着 AI 的修改;后一种 409「changed since」,文件一个字节不变。
// 回归:整份写回旧内容会把 AI 的修改抹掉。
TEST_F(DocumentsHttp, UndoKeepsWhatOthersChanged) {
    start(true);
    const auto path = root() / "in.docx";
    write(path, acecode_test::documents::fixture("features.docx"));
    const auto text = [&path](std::size_t number) { return acecode_test::documents::word_text(bytes_of(path), number, number); };
    const auto was = text(27);
    const auto by_user = [&] {
        const auto done = post("edit", {{"path", "in.docx"}, {"revision", sha256_hex(bytes_of(path))}, {"edits", {{{"action", "set_text"}, {"paragraph", 27}, {"text", "请核对"}}}}});
        ASSERT_EQ(done.status_code, 200) << done.text;
    };
    const auto by_ai = [&](int number) {
        write(path, acecode_test::documents::edit_word(bytes_of(path), {{"action", "set_text"}, {"paragraph", number}, {"text", "AI 改的"}}).bytes);
    };
    by_user();
    by_ai(4);
    const auto undone = post("undo", {{"path", "in.docx"}});
    ASSERT_EQ(undone.status_code, 200) << undone.text;
    EXPECT_EQ(text(27), was);
    EXPECT_NE(text(4).find("AI 改的"), std::string::npos);

    by_user();
    by_ai(27);
    const auto before = bytes_of(path);
    const auto refused = post("undo", {{"path", "in.docx"}});
    EXPECT_EQ(refused.status_code, 409);
    EXPECT_EQ(json::parse(refused.text)["error"], "changed since");
    EXPECT_EQ(bytes_of(path), before);
}

// 场景:在表格预览里拖宽一列、拖高一行,再撤销。
// 期望:回答里带着整张表新的列宽和行高,页面据此就地换上;撤销的回答里是原来的。没动列宽行高的修改不带这两项。
TEST_F(DocumentsHttp, SheetSizesComeBackWithTheChange) {
    start(true);
    const auto path = root() / "book.xlsx";
    write(path, acecode_test::documents::fixture("features.xlsx"));
    const auto view = json::parse(get("workbook", "book.xlsx").text)["sheets"][0];
    const auto edit = [&](const json& one) {
        const auto done = post("edit", {{"path", "book.xlsx"}, {"revision", sha256_hex(bytes_of(path))}, {"edits", json::array({one})}});
        EXPECT_EQ(done.status_code, 200) << done.text;
        return json::parse(done.text)["changes"]["sheets"];
    };
    const auto wide = edit({{"action", "resize"}, {"sheet", "销售"}, {"range", "C:C"}, {"width", 30}});
    ASSERT_EQ(wide.size(), 1u);
    EXPECT_EQ(wide[0]["cells"], json::array());
    EXPECT_NE(wide[0]["columns"].dump().find("[3,3,30.0,false]"), std::string::npos) << wide[0]["columns"];
    const auto tall = edit({{"action", "resize"}, {"sheet", "销售"}, {"range", "3:3"}, {"height", 40.5}});
    EXPECT_NE(tall[0]["rows"].dump().find("[3,40.5,false]"), std::string::npos) << tall[0]["rows"];
    EXPECT_FALSE(edit({{"action", "set_cells"}, {"sheet", "销售"}, {"cell", "K20"}, {"values", 1}})[0].contains("rows"));
    for (int i = 0; i < 2; ++i) ASSERT_EQ(post("undo", {{"path", "book.xlsx"}}).status_code, 200);
    const auto back = json::parse(post("undo", {{"path", "book.xlsx"}}).text)["changes"]["sheets"][0];
    EXPECT_EQ(back["columns"], view["columns"]);
    EXPECT_EQ(back["rows"], view["rows"]);
}

// 场景:页面一边每隔一会儿读内容、查版本号,一边连着存盘(别的页签、杀毒软件也会这样占住文件几毫秒)。
// 期望:每次读到的都是完整的一份,每次存盘都成功。
// 回归表现:偶尔回 500(查版本号时打开文件被拒,系统错误码 32:替换占着文件的几毫秒里,不允许别人改名的打开方式必定失败)
// 或 415(路径在替换的瞬间解析成系统的临时名字),或存盘报「file is in use」,用户白改一次。
TEST_F(DocumentsHttp, ReadingWhileSavingNeverFails) {
    start(true);
    write(root() / "book.xlsx", acecode_test::documents::fixture("features.xlsx"));
    EXPECT_EQ(read_while_saving("book.xlsx", {"documents/revision", "documents/workbook"}, "documents/edit", [](int i) {
        return json{{"action", "set_cells"}, {"sheet", "销售"}, {"cell", "K20"}, {"values", i}};
    }), "");
}

// 场景:同上,换成 Word 预览(给页面的副本和段落清单)。期望与回归表现相同。
TEST_F(DocumentsHttp, ReadingWordWhileSavingNeverFails) {
    start(true);
    write(root() / "in.docx", acecode_test::documents::fixture("features.docx"));
    EXPECT_EQ(read_while_saving("in.docx", {"documents/document", "documents/outline"}, "documents/edit", [](int i) {
        return json{{"action", "set_text"}, {"paragraph", 27}, {"text", "第 " + std::to_string(i) + " 稿"}};
    }), "");
}

// 场景:同上,换成幻灯片(整份内容和版本号)。期望:一次都不失败。
// 回归表现:这几个接口原来连重试都没有,编辑器自己存盘时查一次版本号就可能得到 500 / 404 / 415。
TEST_F(DocumentsHttp, ReadingSlidesWhileSavingNeverFails) {
    start(true);
    write(root() / "deck.pptx", bytes_of(std::filesystem::path(__FILE__).parent_path().parent_path() / "fixtures/slides/features.pptx"));
    EXPECT_EQ(read_while_saving("deck.pptx", {"slides/revision", "slides/document"}, "slides/edit", [](int i) {
        return json{{"action", "set_text"}, {"slide", 1}, {"shape", 2}, {"text", "第 " + std::to_string(i) + " 稿"}};
    }), "");
}

#ifdef _WIN32
// 场景:用户在预览里改一格、撤销、改一页幻灯片,后台刚打开文件还没问清它的位置,别的程序正好存了一次盘(内容没变)。
// 期望:三个写入口都照常存进这个文件。
// 回归表现:位置变成系统的临时名。改一格和撤销回 403「document is read-only here」;幻灯片回 200,改的却是那份临时文件,
// 用户的修改随它一起消失。
TEST_F(DocumentsHttp, SavingRightThroughAnotherSaveIsNotReadOnly) {
    using Swap = acecode::test::ReplacedWhileResolving;
    start(true);
    const auto book = root() / "book.xlsx";
    const auto deck = root() / "deck.pptx";
    const auto sheet_before = acecode_test::documents::fixture("features.xlsx");
    const auto deck_before = bytes_of(std::filesystem::path(__FILE__).parent_path().parent_path() / "fixtures/slides/features.pptx");
    write(book, sheet_before);
    write(deck, deck_before);
    const auto during_a_save = [this](const std::filesystem::path& file, const std::string& what, json body) {
        Swap swap(file, Swap::Stage::InPlace);
        body["cwd"] = cwd;
        body["path"] = path_to_utf8(file.filename());
        const auto done = cpr::Post(cpr::Url{url(what)}, cpr::Header{{"Content-Type", "application/json"}}, cpr::Body{body.dump()});
        EXPECT_TRUE(swap.happened()) << what;
        std::filesystem::remove(swap.aside());
        return std::to_string(done.status_code) + (done.status_code == 200 ? "" : done.text);
    };
    const json cell{{"action", "set_cells"}, {"sheet", "销售"}, {"cell", "K20"}, {"values", 7}};
    EXPECT_EQ(during_a_save(book, "documents/edit", {{"revision", sha256_hex(sheet_before)}, {"edits", json::array({cell})}}), "200");
    EXPECT_NE(bytes_of(book), sheet_before);
    EXPECT_EQ(during_a_save(book, "documents/undo", json::object()), "200");
    EXPECT_EQ(bytes_of(book), sheet_before);
    const json title{{"action", "set_text"}, {"slide", 1}, {"shape", 2}, {"text", "新标题"}};
    EXPECT_EQ(during_a_save(deck, "slides/edit", {{"revision", sha256_hex(deck_before)}, {"edits", json::array({title})}}), "200");
    EXPECT_NE(bytes_of(deck), deck_before);
}
#endif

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
    const json filled{{"action", "set_cells"}, {"sheet", "销售"}, {"cell", "D9"}, {"values", "?"}};
    EXPECT_EQ(send("000000000000", filled).status_code, 409);
    const auto revision = sha256_hex(bytes);
    const auto taken = send(revision, {{"action", "set_cells"}, {"sheet", "销售"}, {"cell", "H1"}, {"values", "?"}});
    EXPECT_EQ(taken.status_code, 422);
    EXPECT_NE(json::parse(taken.text)["detail"].get<std::string>().find("is inside the merged cells G1:H1"), std::string::npos);
    EXPECT_EQ(send(revision, filled, path_to_utf8(outside)).status_code, 403);
    EXPECT_EQ(post("undo", {{"path", "book.xlsx"}}, path_to_utf8(outside)).status_code, 403);
    EXPECT_EQ(post("edit", {{"path", "book.xlsx"}}).status_code, 400);
    EXPECT_EQ(bytes_of(root() / "book.xlsx"), bytes);
    EXPECT_EQ(send(revision, filled).status_code, 200);
}

// 场景:普通浏览器用的 daemon。期望:内容能看,不能改。
TEST_F(DocumentsHttp, BrowserDaemonCannotEdit) {
    start(false);
    const auto bytes = acecode_test::documents::fixture("features.docx");
    write(root() / "in.docx", bytes);
    EXPECT_EQ(get("outline", "in.docx").status_code, 200);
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

#ifdef ACECODE_ENABLE_MOBILE_REMOTE
// 手机上做电脑侧栏菜单和侧面板里的事:置顶、改名、归档、搜索、看项目文件与改动、复制会话,
// 以及每一轮的过程数据(每一步是什么、用了多久、总结与按钮)。全部走网页那批接口。
#include "daemon/mobile/present.hpp"
#include "agent/agent_loop.hpp"
#include "session/session_manager.hpp"
#include "session/session_serializer.hpp"
#include "session/turn_timing.hpp"
#include "test_support/daemon/mobile_local_host.hpp"
#include "utils/time.hpp"
#include <cstdlib>
#include <fstream>

namespace acecode::daemon {
namespace {
class MobileDesk : public MobileLocalHost {
protected:
    std::string workspace = digest(project).substr(0, 32);
    std::filesystem::path place(const std::string& name) { return std::filesystem::path(project) / name; }
    void write(const std::string& name, const std::string& body) {
        std::filesystem::create_directories(place(name).parent_path());
        std::ofstream(place(name), std::ios::binary) << body;
    }
    Json row(SessionBridge& bridge, const std::string& id) { return find(ask(bridge, {{"type", "list"}}).at("sessions"), id); }
    Json manage(SessionBridge& bridge, const std::string& id, const std::string& change, const Json& extra = Json::object()) {
        Json request = {{"topic", "manage"}, {"workspace", workspace}, {"session", id}, {"change", change}};
        request.update(extra);
        return inquire(bridge, request);
    }
    Json about(const std::string& topic, const std::string& id, const Json& extra = Json::object()) const {
        Json request = {{"topic", topic}, {"workspace", workspace}, {"session", id}};
        request.update(extra);
        return request;
    }
    void open(SessionBridge& bridge, const std::string& id) {
        ask(bridge, {{"type", "list"}});
        ASSERT_EQ(text(ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", id}}), "type"), "snapshot");
    }
    // 直接写会话记录,省得让模型真的跑一轮。
    void record(const std::string& id, const std::vector<ChatMessage>& messages) {
        store(project, id);
        std::ofstream out(SessionStorage::session_path(SessionStorage::get_project_dir(project), id), std::ios::binary);
        for (const auto& message : messages) out << serialize_message(message) << "\n";
    }
    static ChatMessage said(const std::string& role, const std::string& content, const std::string& uuid, const Json& metadata = Json::object()) {
        ChatMessage message;
        message.role = role; message.content = content; message.uuid = uuid; message.metadata = metadata;
        message.timestamp = "2026-12-30T01:02:03Z";
        return message;
    }
    // 一轮:读文件、跑失败的命令、以总结收尾,用时 175 秒。
    static std::vector<ChatMessage> round(const std::string& user) {
        TurnTimingRecord timing;
        timing.user_message_uuid = user; timing.started_at_ms = 1000; timing.completed_at_ms = 176000; timing.duration_ms = 175000;
        timing.status = "completed";
        auto closing = make_turn_timing_message(timing, "2026-12-30T01:05:00Z");
        closing.metadata["turn_usage"] = {{"turn_id", user}, {"total_tokens", 5000}, {"cache_read_tokens", 3800}, {"models", {{{"name", "deep"}, {"model", "deep-1"}}}}};
        auto read = said("tool", "body", "", {{"tool_name", "file_read"}, {"tool_success", true},
            {"tool_summary", {{"verb", "Read"}, {"object", "src/main.cpp"}, {"metrics", Json::array()}}}});
        read.tool_call_id = user + "-1";
        auto run = said("tool", "boom", "", {{"tool_name", "bash"}, {"tool_success", false},
            {"tool_summary", {{"verb", "Ran"}, {"object", "make test"}, {"metrics", {{"+", "x"}, {"exit", "2"}}}}}});
        run.tool_call_id = user + "-2";
        auto done = said("tool", "Task completion recorded.", "", {{"tool_name", "task_complete"}, {"tool_success", true},
            {"wrap_up", {{"recap", "测试已修好。"}, {"box", true}, {"ask", "要提交吗？"}, {"actions", {{{"label", "提交"}}, {{"label", "先不提交"}}}}}}});
        done.tool_call_id = user + "-3";
        return {said("user", "修好测试", user), read, run, done, closing};
    }
};
} // namespace

// 触发场景:在手机的任务列表里置顶、改名、标未读、归档、取消归档。
// 期望行为:电脑侧栏的数据跟着变;归档后从列表消失,出现在「已归档」里,取回后又回到列表;空标题、不认识的动作、
// 别的项目的会话一律拒绝。
TEST_F(MobileDesk, ManagesSessionsLikeTheSidebar) {
    store(project, "alpha");
    store(project, "beta");
    store(other, "elsewhere");
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    EXPECT_TRUE(flag(manage(bridge, "alpha", "pin"), "ok"));
    EXPECT_TRUE(flag(row(bridge, "alpha"), "pinned"));
    EXPECT_TRUE(flag(manage(bridge, "alpha", "unpin"), "ok"));
    EXPECT_FALSE(flag(row(bridge, "alpha"), "pinned"));
    EXPECT_TRUE(flag(manage(bridge, "alpha", "rename", {{"title", "新名字"}}), "ok"));
    EXPECT_EQ(text(row(bridge, "alpha"), "title"), "新名字");
    EXPECT_EQ(text(manage(bridge, "alpha", "rename", {{"title", "  "}}), "error"), "bad_request");
    EXPECT_TRUE(flag(manage(bridge, "alpha", "unread"), "ok"));
    EXPECT_TRUE(flag(row(bridge, "alpha"), "unread"));
    EXPECT_TRUE(flag(manage(bridge, "alpha", "archive"), "ok"));
    EXPECT_TRUE(row(bridge, "alpha").empty());
    EXPECT_FALSE(row(bridge, "beta").empty());
    const auto archived = inquire(bridge, {{"topic", "archived"}});
    ASSERT_EQ(archived.at("sessions").size(), 1u) << archived.dump();
    EXPECT_EQ(text(archived.at("sessions").at(0), "id"), "alpha");
    EXPECT_EQ(text(archived.at("sessions").at(0), "workspace"), workspace);
    EXPECT_TRUE(flag(manage(bridge, "alpha", "unarchive"), "ok"));
    EXPECT_FALSE(row(bridge, "alpha").empty());
    EXPECT_EQ(text(manage(bridge, "alpha", "purge"), "error"), "bad_request");
    EXPECT_EQ(text(manage(bridge, "elsewhere", "pin"), "error"), "denied");
    EXPECT_EQ(text(manage(bridge, "../alpha", "pin"), "error"), "denied");
}

// 触发场景:手机搜索一个只在标题里、另一个只在用户说过的话里出现的词。
// 期望行为:两种都能找到,内容命中带一段原文,标题同时命中也带;读取还没完成时会说 partial,继续问直到完成。
TEST_F(MobileDesk, SearchCoversTitlesAndWhatTheUserWrote) {
    record("chat", {said("user", "请把 zebra 检查一遍", "u1"), said("assistant", "好", "")});
    store(project, "titled", [](SessionMeta& meta) { meta.title = "zebra 报告"; });
    record("both", {said("user", "把 zebra 的数据补进报告", "u2"), said("assistant", "好", "")});
    store(project, "both", [](SessionMeta& meta) { meta.title = "zebra 数据"; });
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    Json reply;
    for (int i = 0; i < 100; ++i) {
        reply = inquire(bridge, {{"topic", "search"}, {"query", "zebra"}});
        if (!flag(reply, "partial") && reply.at("sessions").size() == 3) break;
        std::this_thread::sleep_for(50ms);
    }
    ASSERT_EQ(reply.at("sessions").size(), 3u) << reply.dump();
    // 标题和正文都命中的只列一行,也带上原文。
    EXPECT_NE(text(find(reply.at("sessions"), "both"), "snippet").find("补进报告"), std::string::npos) << reply.dump();
    EXPECT_EQ(text(find(reply.at("sessions"), "titled"), "workspace"), workspace);
    EXPECT_NE(text(find(reply.at("sessions"), "chat"), "snippet").find("zebra"), std::string::npos);
    EXPECT_TRUE(inquire(bridge, {{"topic", "search"}, {"query", ""}}).at("sessions").empty());
}

// 触发场景:在手机上逐层打开项目文件夹,点开一个文件;点回复里的文件链接。
// 期望行为:文件夹在前;每一行只带编号,凭编号才能进下一层、取内容,文件夹的编号不能当文件下载;链接里的行号认得出来,
// 指到项目外面(含 .. 和绝对路径)的链接打不开。
TEST_F(MobileDesk, BrowsesTheProjectById) {
    write("README.md", "read me\n");
    write("src/deep/main.cpp", "int main() {}\n");
    write("../outside.txt", "secret\n");
    store(project, "chat");
    SessionBridge bridge(services(), everything());
    open(bridge, "chat");
    const auto top = inquire(bridge, about("files", "chat"));
    ASSERT_EQ(top.at("files").size(), 2u) << top.dump();
    EXPECT_EQ(text(top.at("files").at(0), "name"), "src");
    EXPECT_TRUE(flag(top.at("files").at(0), "folder"));
    const auto source = inquire(bridge, about("files", "chat", {{"folder", text(top.at("files").at(0), "id")}}));
    const auto deep = inquire(bridge, about("files", "chat", {{"folder", text(source.at("files").at(0), "id")}}));
    ASSERT_EQ(deep.at("files").size(), 1u) << deep.dump();
    EXPECT_EQ(text(deep.at("files").at(0), "path"), "src/deep/main.cpp");
    const auto fetch = [&](const std::string& id) { return ask(bridge, {{"type", "fetch"}, {"watch", "w"}, {"file", id}, {"offset", 0}}); };
    EXPECT_EQ(fetch(text(deep.at("files").at(0), "id")).value("size", 0), 14);
    EXPECT_EQ(text(fetch(text(top.at("files").at(0), "id")), "error"), "denied");
    EXPECT_EQ(text(inquire(bridge, about("files", "chat", {{"folder", "nothing"}})), "error"), "missing");
    const auto link = [&](const std::string& target) { return inquire(bridge, about("locate", "chat", {{"link", target}})); };
    const auto found = link("src/deep/main.cpp:12:3");
    ASSERT_TRUE(found.contains("file")) << found.dump();
    EXPECT_EQ(found.value("line", 0), 12);
    EXPECT_EQ(text(found.at("file"), "name"), "main.cpp");
    EXPECT_EQ(fetch(text(found.at("file"), "id")).value("size", 0), 14);
    EXPECT_EQ(link("src/deep/main.cpp#L7").value("line", 0), 7);
    EXPECT_TRUE(link(place("README.md").string()).contains("file"));
    EXPECT_EQ(text(link("../outside.txt"), "error"), "outside");
    EXPECT_EQ(text(link((place("..") / "outside.txt").string()), "error"), "outside");
    EXPECT_EQ(text(link("src/none.cpp"), "error"), "missing");
}

TEST_F(MobileDesk, SearchesUnopenedFoldersAndRechecksLinksBeforeFetch) {
    write("src/deep/QuickStart.html", "hello");
    write(".hidden/QuickStart.html", "hidden");
    write("../outside.txt", "secret");
    std::error_code ec;
    std::filesystem::create_symlink(place("../outside.txt"), place("quick-link"), ec);
    store(project, "chat");
    SessionBridge bridge(services(), everything());
    open(bridge, "chat");
    const auto results = inquire(bridge, about("files", "chat", {{"query","quick"}}));
    EXPECT_TRUE(flag(results,"complete"));
    EXPECT_EQ(text(results,"query"),"quick");
    ASSERT_EQ(results.at("files").size(), 1u) << results.dump();
    const auto& file = results.at("files").at(0);
    EXPECT_EQ(text(file,"path"), "src/deep/QuickStart.html");
    const Json fetch = {{"type","fetch"},{"watch","w"},{"file",text(file,"id")},{"offset",0}};
    EXPECT_EQ(ask(bridge,fetch).value("size",0),5);
    if (!ec) {
        std::filesystem::remove(place("src/deep/QuickStart.html"));
        std::filesystem::create_symlink(place("../outside.txt"),place("src/deep/QuickStart.html"));
        EXPECT_EQ(text(ask(bridge,fetch),"error"),"denied");
    }
    EXPECT_EQ(text(inquire(bridge,about("files","chat",{{"query",std::string(513,'x')}})),"error"),"bad_request");
}

// 触发场景:项目在 git 里,手机打开「改动」,再点一个文件看差异。
// 期望行为:列出改过的和新建的文件;差异从 @@ 开始,不带 git 的头几行;改动的编号不能当文件下载。
TEST_F(MobileDesk, ShowsTheWorkingTreeAgainstTheLastCommit) {
    write("a.txt", "one\ntwo\n");
#ifdef _WIN32
    const std::string quiet = " >nul 2>&1";
#else
    const std::string quiet = " >/dev/null 2>&1";
#endif
    const auto git = [&](const std::string& command) {
        return std::system(("git -C \"" + project + "\" -c user.name=t -c user.email=t@t " + command + quiet).c_str());
    };
    if (git("init") || git("add -A") || git("commit -m start")) GTEST_SKIP() << "git is not available";
    write("a.txt", "one\n2\n");
    write("b.txt", "new\n");
    store(project, "chat");
    SessionBridge bridge(services(), everything());
    open(bridge, "chat");
    const auto body = inquire(bridge, about("changes", "chat"));
    ASSERT_EQ(body.at("files").size(), 2u) << body.dump();
    const auto& file = text(body.at("files").at(0), "path") == "a.txt" ? body.at("files").at(0) : body.at("files").at(1);
    EXPECT_EQ(file.value("additions", 0), 1);
    const auto shown = inquire(bridge, about("changes", "chat", {{"file", text(file, "id")}}));
    ASSERT_FALSE(shown.at("lines").empty()) << shown.dump();
    EXPECT_EQ(shown.at("lines").at(0).get<std::string>().rfind("@@", 0), 0u);
    EXPECT_NE(shown.dump().find("+2"), std::string::npos);
    EXPECT_EQ(text(ask(bridge, {{"type", "fetch"}, {"watch", "w"}, {"file", text(file, "id")}, {"offset", 0}}), "error"), "denied");
    EXPECT_FALSE(text(inquire(bridge, {{"topic", "branches"}, {"workspace", workspace}}), "branch").empty());

    ASSERT_EQ(git("branch -M main"),0);
    ASSERT_EQ(git("checkout -b feature"),0);
    ASSERT_EQ(git("add b.txt"),0);
    ASSERT_EQ(git("commit -m feature"),0);
    ASSERT_EQ(git("add a.txt"),0);
    write("a.txt","one\nthree\n");
    write("untracked.txt","untracked\n");
    const auto check = [&](const char* scope, const char* path, size_t count, const char* line) {
        const auto list = inquire(bridge,about("changes","chat",{{"scope",scope}}));
        ASSERT_EQ(text(list,"scope"),scope) << list.dump();
        ASSERT_EQ(list.at("files").size(),count) << list.dump();
        const auto& first = list.at("files").at(0);
        EXPECT_EQ(text(first,"path"),path);
        const auto patch = inquire(bridge,about("changes","chat",{{"scope",scope},{"file",text(first,"id")}}));
        EXPECT_EQ(text(patch,"scope"),scope);
        EXPECT_NE(patch.dump().find(line),std::string::npos) << patch.dump();
    };
    check("unstaged","a.txt",2,"-2");
    check("staged","a.txt",1,"+2");
    check("branch","b.txt",1,"+new");
    check("uncommitted","a.txt",2,"-two");
    EXPECT_EQ(text(inquire(bridge,about("changes","chat",{{"scope","unknown"}})),"error"),"bad_request");
}

// 触发场景:手机打开一个跑过一轮的会话。
// 期望行为:每一步说清是什么活动、对象是什么、成没成;总结是这一轮的回复,带着电脑上那几个按钮;最后一行说用了多久、
// 花了多少没命中缓存的 token、哪个模型。
TEST_F(MobileDesk, RowsSayWhatEachStepWasAndHowLongTheTurnTook) {
    record("chat", round("0b7c0000-0000-4000-8000-000000000001"));
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const auto shown = ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", "chat"}});
    const auto& rows = shown.at("items");
    ASSERT_EQ(rows.size(), 5u) << shown.dump();
    EXPECT_EQ(text(rows.at(1), "activity"), "read");
    EXPECT_EQ(text(rows.at(1), "object"), "src/main.cpp");
    EXPECT_FALSE(rows.at(1).contains("failed"));
    EXPECT_EQ(text(rows.at(2), "activity"), "run");
    EXPECT_TRUE(flag(rows.at(2), "failed"));
    EXPECT_FALSE(rows.at(2).contains("added")) << "not a number";
    EXPECT_EQ(text(rows.at(3), "kind"), "assistant");
    EXPECT_EQ(text(rows.at(3), "text"), "测试已修好。");
    EXPECT_EQ(text(rows.at(3), "ask"), "要提交吗？");
    EXPECT_EQ(rows.at(3).at("actions"), Json::array({"提交", "先不提交"}));
    EXPECT_EQ(text(rows.at(4), "kind"), "turn");
    EXPECT_EQ(rows.at(4).value("seconds", 0), 175);
    EXPECT_EQ(rows.at(4).value("tokens", 0), 1200);
    EXPECT_EQ(text(rows.at(4), "model"), "deep");
}

// 触发场景:两轮的总结一字不差,在手机上从第一轮的总结「分叉」;再复制整个会话。
// 期望行为:新会话只到第一轮为止,不会落到最后一轮;复制整个会话则两轮都在。
TEST_F(MobileDesk, CopiesUpToTheRowThatWasTapped) {
    auto messages = round("0b7c0000-0000-4000-8000-000000000001");
    for (auto& message : round("0b7c0000-0000-4000-8000-000000000002")) messages.push_back(std::move(message));
    record("chat", messages);
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const auto shown = ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", "chat"}});
    const auto questions = [&](const Json& reply) {
        const auto copy = ask(bridge, {{"type", "watch"}, {"watch", "c"}, {"workspace", workspace}, {"session", text(reply, "session")}});
        int count = 0;
        for (const auto& item : copy.value("items", Json::array())) count += text(item, "kind") == "user";
        return count;
    };
    EXPECT_EQ(questions(inquire(bridge, about("copy", "chat", {{"row", text(shown.at("items").at(3), "id")}}))), 1);
    EXPECT_EQ(questions(inquire(bridge, about("copy", "chat"))), 2);
    EXPECT_EQ(text(inquire(bridge, about("copy", "chat", {{"row", "missing"}})), "error"), "missing");
}

// 触发场景:模型更新了计划步骤。
// 期望行为:手机不用问就收到每一步的内容与状态。
TEST_F(MobileDesk, PlanStepsFollowTheComputer) {
    store(project, "chat");
    SessionBridge bridge(services(), everything());
    open(bridge, "chat");
    registry->acquire("chat")->sm->set_todos({{"1", "找到原因", "completed"}, {"2", "修好\n并测试", "in_progress"}});
    const auto frame = wait(bridge, [](const Json& item) { return text(item, "type") == "controls" && item.contains("plan"); });
    EXPECT_EQ(frame.at("plan"), Json::array({{{"text", "找到原因"}, {"state", "completed"}}, {{"text", "修好 并测试"}, {"state", "in_progress"}}}));
}

// 触发场景:手机改写最后一条消息再发;之后拿着旧消息的编号又改一次。
// 期望行为:原来那条和它后面的内容离开会话,新内容开始新的一轮;旧编号被拒绝,会话不变。
TEST_F(MobileDesk, RewritesTheLastMessage) {
    const std::string first = "0b7c0000-0000-4000-8000-000000000001";
    record("chat", round(first));
    model->push_text("改好了");
    SessionBridge bridge(services(), everything());
    open(bridge, "chat");
    const auto change = [&](const std::string& operation) {
        return ask(bridge, {{"type", "edit"}, {"operation", operation}, {"workspace", workspace}, {"session", "chat"}, {"text", "换个修法"}, {"message", first}});
    };
    EXPECT_EQ(text(change("11111111-1111-1111-1111-111111111111"), "state"), "accepted");
    wait(bridge, [](const Json& frame) { return text(frame, "kind") == "status" && !flag(frame, "busy"); });
    const auto after = ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", "chat"}});
    EXPECT_EQ(text(after.at("items").at(0), "text"), "换个修法") << after.dump();
    const auto again = change("22222222-2222-2222-2222-222222222222");
    EXPECT_EQ(text(again, "state"), "rejected");
    EXPECT_EQ(text(again, "error"), "not_latest");
    // 命令不是消息,不能顶替原来那一条;会话保持原样。
    const auto last = text(after.at("items").at(0), "id");
    const auto command = ask(bridge, {{"type", "edit"}, {"operation", "33333333-3333-3333-3333-333333333333"}, {"workspace", workspace},
        {"session", "chat"}, {"text", "/compact"}, {"message", last}});
    EXPECT_EQ(text(command, "error"), "plain_command");
}

// 触发场景:旧的中继授权(窄范围)发来同样的请求。
// 期望行为:一项都不给;打开会话能看到用时,但不告诉它是哪个模型、花了多少。
TEST_F(MobileDesk, NarrowGrantsGetNoneOfIt) {
    record("chat", round("0b7c0000-0000-4000-8000-000000000001"));
    Database relay(data);
    SessionBridge bridge({*registry, *client, *server, relay, jobs}, only(project));
    ask(bridge, {{"type", "list"}});
    for (const auto* topic : {"archived", "search", "files", "changes", "manage", "background", "copy"})
        EXPECT_EQ(text(inquire(bridge, about(topic, "chat", {{"query", "x"}, {"change", "archive"}})), "error"), "denied") << topic;
    EXPECT_EQ(text(ask(bridge, {{"type", "edit"}, {"operation", "11111111-1111-1111-1111-111111111111"}, {"workspace", workspace},
        {"session", "chat"}, {"text", "x"}, {"message", "y"}}), "error"), "denied");
    const auto shown = ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", "chat"}});
    EXPECT_EQ(shown.at("items").back().value("seconds", 0), 175) << shown.dump();
    EXPECT_FALSE(shown.at("items").back().contains("model"));
    EXPECT_FALSE(shown.at("items").back().contains("tokens"));
}

// 触发场景:后台命令结束、别的智能体来信,这些记录以用户的身份存着。
// 期望行为:手机上是一行说明,不冒充用户说过的话。
TEST(MobilePresentation, NoticesAreNotTheUsersWords) {
    const auto row = [](const Json& metadata) {
        return presentation::message({{"id", "n"}, {"role", "user"}, {"content", "<background-task>…"}, {"metadata", metadata}});
    };
    const auto task = row({{"background_task", {{"kind", "shell"}, {"state", "failed"}, {"title", "npm run build"}}}});
    EXPECT_EQ(text(task, "kind"), "status");
    EXPECT_EQ(text(task, "text"), "后台命令失败：npm run build");
    EXPECT_EQ(text(row({{"inter_agent", {{"sender", "/root/检查"}}}}), "text"), "来自 /root/检查 的消息");
    EXPECT_EQ(presentation::progress({{"phase", "model_waiting"}}), "正在思考");
    EXPECT_EQ(presentation::progress({{"phase", "tool_running"}, {"preamble", {{"title", "正在读取 3 个文件"}}}}), "正在读取 3 个文件");
}
} // namespace acecode::daemon
#endif

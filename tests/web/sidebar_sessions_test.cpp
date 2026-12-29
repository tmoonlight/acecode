#include <gtest/gtest.h>
#include <cpr/cpr.h>

#include "web/server.hpp"
#include "desktop/daemon_supervisor.hpp"
#include "session/sidebar_tree.hpp"
#include "loop/loop_store.hpp"
#include "session/session_pin_store.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "workspace/workspace_registry.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "utils/cwd_hash.hpp"
#include "utils/joining_thread.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace acecode;
using nlohmann::json;
using namespace std::chrono_literals;

class SidebarSessionsHttp : public testing::Test {
protected:
    acecode_test::MemoryTestHome home{"sidebar-http"};
    std::string cwd = home.workspace_cwd("workspace");
    std::string projects = (home.root() / ".acecode" / "projects").string();
    std::string cache = (home.root() / "no-workspace").string();
    AppConfig config;
    ToolExecutor tools;
    desktop::WorkspaceRegistry workspaces;
    loop::LoopStore loops{home.root() / "loops.sqlite3"};
    std::unique_ptr<SessionRegistry> registry;
    std::unique_ptr<LocalSessionClient> client;
    std::unique_ptr<web::WebServer> server;
    JoiningThread worker;

    void SetUp() override {
        ASSERT_TRUE(loops.initialize());
        config.web.bind = "127.0.0.1";
        config.web.port = desktop::pick_free_loopback_port();
        workspaces.register_new(projects, cwd);
        SessionRegistryDeps session_deps;
        session_deps.cwd = cwd;
        session_deps.tools = &tools;
        session_deps.no_workspace_cache_root = cache;
        registry = std::make_unique<SessionRegistry>(std::move(session_deps));
        client = std::make_unique<LocalSessionClient>(*registry);
        web::WebServerDeps deps;
        deps.web_cfg = &config.web;
        deps.app_config = &config;
        deps.cwd = cwd;
        deps.config_path = (home.root() / "config.json").string();
        deps.sync_model_reasoning = false;
        deps.token = "sidebar-fixture";
        deps.projects_dir = projects;
        deps.no_workspace_cache_root = cache;
        deps.workspace_registry = &workspaces;
        deps.session_client = client.get();
        deps.session_registry = registry.get();
        deps.loop_store = &loops;
        server = std::make_unique<web::WebServer>(std::move(deps));
        worker = JoiningThread([this] { server->run(); });
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (cpr::Get(cpr::Url{url("/api/health")}, cpr::Timeout{200}).status_code == 200) return;
            std::this_thread::sleep_for(10ms);
        }
        FAIL() << "sidebar HTTP fixture did not start";
    }
    void TearDown() override {
        if (server) server->stop();
        worker.join();
        server.reset();
        client.reset();
        registry.reset();
    }
    std::string url(const std::string& path) const {
        return "http://127.0.0.1:" + std::to_string(config.web.port) + path;
    }
    std::string endpoint() const { return "/api/workspaces/" + compute_cwd_hash(cwd) + "/session-sidebar"; }
    void record(const std::string& id, const std::string& loop = {}) {
        SessionMeta meta;
        meta.id = id; meta.cwd = cwd; meta.title = id;
        meta.created_at = id; meta.updated_at = id; meta.loop_id = loop;
        const auto directory = SessionStorage::get_project_dir(cwd);
        std::filesystem::create_directories(directory);
        ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory, id), meta));
    }
    json get(const cpr::Parameters& query = {}) {
        auto response = cpr::Get(cpr::Url{url(endpoint())}, query, cpr::Timeout{3000});
        EXPECT_EQ(response.status_code, 200) << response.text;
        return json::parse(response.text);
    }
    cpr::Response move(const std::string& source, const std::string& target, const std::string& placement) {
        return cpr::Post(cpr::Url{url(endpoint())}, cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"source", source}, {"target", target}, {"placement", placement}}.dump()}, cpr::Timeout{3000});
    }
    // 磁盘上的一个无工作区会话(「任务」):自己的工作目录、自己的项目目录。
    // 创建时间和更新时间都用 id,所以按 id 的字典序倒排就是列表顺序。
    void store_task(const std::string& id, const std::string& loop = {}) {
        const auto task_cwd = (std::filesystem::path(cache) / id).string();
        std::filesystem::create_directories(task_cwd);
        const auto directory = SessionStorage::get_project_dir(task_cwd);
        std::filesystem::create_directories(directory);
        SessionMeta meta;
        meta.id = id; meta.cwd = task_cwd; meta.title = id; meta.no_workspace = true;
        meta.created_at = id; meta.updated_at = id; meta.loop_id = loop;
        ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory, id), meta));
    }
    json tasks(const cpr::Parameters& query = {}) {
        auto response = cpr::Get(cpr::Url{url("/api/session-sidebar")}, query, cpr::Timeout{3000});
        EXPECT_EQ(response.status_code, 200) << response.text;
        return json::parse(response.text);
    }
    void mark_task(const std::string& id, const std::string& action) {
        const auto marked = cpr::Post(cpr::Url{url("/api/session-batch")},
            cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"action", action}, {"items", json::array({
                {{"session_id", id}, {"no_workspace", true}}
            })}}.dump()}, cpr::Timeout{3000});
        ASSERT_EQ(marked.status_code, 200) << marked.text;
    }
    void mark_task_unread(const std::string& id) { mark_task(id, "unread"); }
    static std::vector<std::string> row_ids(const json& rows) {
        std::vector<std::string> ids;
        for (const auto& row : rows) ids.push_back(row.value("id", std::string{}));
        return ids;
    }
};

TEST_F(SidebarSessionsHttp, BatchMovePersistsOrderAndRejectsPartialOrMalformedRequests) {
    record("run-1", "a"); record("run-2", "a"); record("receiver", "b");
    const auto post = [&](const json& sources) {
        return cpr::Post(cpr::Url{url(endpoint())}, cpr::Header{{"Content-Type", "application/json"}},
            cpr::Body{json{{"sources", sources}, {"target", "loop:b"}, {"placement", "inside"}}.dump()},
            cpr::Timeout{3000});
    };
    auto response = post(json::array({"session:run-2", "session:run-1"}));
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto page = get({{"expanded", "[\"loop:b\"]"}});
    ASSERT_EQ(page["sessions"].size(), 4u);
    EXPECT_EQ(page["sessions"][2]["id"], "run-2");
    EXPECT_EQ(page["sessions"][3]["id"], "run-1");
    const auto layout_path = std::filesystem::path(SessionStorage::get_project_dir(cwd)) / "sidebar_sessions.json";
    const auto saved = read_sidebar_layout(layout_path);
    for (const auto& sources : {json::array({"session:run-1", "missing"}), json::array(),
                               json::array({"session:run-1", 42}), json("wrong")}) {
        EXPECT_EQ(post(sources).status_code, 409);
        EXPECT_EQ(read_sidebar_layout(layout_path), saved);
    }
}

TEST_F(SidebarSessionsHttp, PagesGroupsAndReturnsAllExpandedHistory) {
    for (int i = 10; i < 23; ++i) record("run-" + std::to_string(i), "daily");
    for (int i = 0; i < 6; ++i) record("normal-" + std::to_string(i));
    auto page = get({{"limit", "5"}});
    EXPECT_EQ(page["total"], 7);
    EXPECT_EQ(page["sessions"].size(), 5u);
    EXPECT_TRUE(page["has_more"].get<bool>());
    EXPECT_EQ(page["sessions"][0]["id"], "sidebar-group:loop:daily");
    EXPECT_EQ(page["sessions"][0]["sidebar_latest_session_id"], "run-22");
    // 13 次运行都已读、都不在内存里:组头只报个数,不逐个带它们的状态。
    EXPECT_EQ(page["sessions"][0]["sidebar_child_count"], 13);
    EXPECT_TRUE(page["sessions"][0]["sidebar_members"].empty());
    // 场景:分组折叠时点组头,前端要直接打开最新一次执行,而子行这时并未下发。
    // 期望:组头带上那次执行的完整行(真实 id、标题、所属工作区),不是组头的合成字段。
    const auto& latest = page["sessions"][0]["sidebar_latest_session"];
    EXPECT_EQ(latest["id"], "run-22");
    EXPECT_EQ(latest["title"], "run-22");
    EXPECT_EQ(latest["workspace_hash"], compute_cwd_hash(cwd));
    EXPECT_FALSE(latest.contains("sidebar_group"));
    page = get({{"limit", "5"}, {"expanded", "[\"loop:daily\"]"}});
    EXPECT_EQ(page["sessions"].size(), 18u);
    EXPECT_EQ(page["visible_roots"], 5);
    EXPECT_EQ(page["sessions"][1]["id"], "run-22");
    EXPECT_EQ(page["sessions"][13]["id"], "run-10");
    page = get({{"limit", "5"}, {"reveal", "run-10"}});
    EXPECT_EQ(page["sessions"].size(), 18u);
    page = get({{"limit", "5"}, {"reveal", "normal-0"}});
    EXPECT_FALSE(page["has_more"].get<bool>());
    EXPECT_EQ(page["visible_roots"], 7);
}

TEST_F(SidebarSessionsHttp, DetachPersistsAndRejectsThirdLevelWithoutChangingData) {
    record("run-1", "a"); record("run-2", "a"); record("receiver", "b"); record("other");
    auto response = move("session:run-1", "loop:b", "before");
    ASSERT_EQ(response.status_code, 200) << response.text;
    record("run-3", "a");
    auto page = get();
    EXPECT_EQ(page["total"], 4);
    response = move("session:run-1", "loop:b", "inside");
    ASSERT_EQ(response.status_code, 200) << response.text;
    page = get({{"expanded", "[\"loop:b\"]"}});
    bool associated = false;
    for (const auto& row : page["sessions"]) {
        if (row["id"] == "run-1") {
            EXPECT_EQ(row["sidebar_parent_key"], "loop:b");
            EXPECT_EQ(row["loop_execution"]["loop_id"], "a");
            associated = true;
        }
    }
    EXPECT_TRUE(associated);
    const auto before = read_sidebar_layout(std::filesystem::path(SessionStorage::get_project_dir(cwd)) / "sidebar_sessions.json");
    EXPECT_EQ(move("loop:b", "loop:a", "inside").status_code, 409);
    EXPECT_EQ(move("session:other", "session:run-1", "inside").status_code, 409);
    EXPECT_EQ(move("loop:a", "session:run-1", "before").status_code, 409);
    EXPECT_EQ(read_sidebar_layout(std::filesystem::path(SessionStorage::get_project_dir(cwd)) / "sidebar_sessions.json"), before);
    auto meta_path = SessionStorage::meta_path(SessionStorage::get_project_dir(cwd), "receiver");
    auto meta = SessionStorage::read_meta(meta_path); meta.archived = true;
    ASSERT_TRUE(SessionStorage::write_meta(meta_path, meta));
    page = get();
    bool promoted = false;
    for (const auto& row : page["sessions"]) if (row["id"] == "run-1") {
        EXPECT_EQ(row["sidebar_parent_key"], "");
        promoted = true;
    }
    EXPECT_TRUE(promoted);
}

TEST_F(SidebarSessionsHttp, OrdinaryRootsRejectChildrenWithoutChangingSavedLayout) {
    record("run", "daily"); record("normal"); record("other");
    ASSERT_EQ(move("session:other", "session:normal", "before").status_code, 200);
    const auto layout_path = std::filesystem::path(SessionStorage::get_project_dir(cwd)) / "sidebar_sessions.json";
    const auto before = read_sidebar_layout(layout_path);
    for (const auto& source : {"session:other", "session:run"}) {
        const auto response = move(source, "session:normal", "inside");
        EXPECT_EQ(response.status_code, 409) << response.text;
        EXPECT_EQ(json::parse(response.text)["error"], "SIDEBAR_SCHEDULED_PARENT_ONLY");
    }
    EXPECT_EQ(read_sidebar_layout(layout_path), before);
    const auto page = get({{"expanded", "[\"session:normal\"]"}});
    EXPECT_EQ(page["total"], 3);
    for (const auto& row : page["sessions"]) if (!row.value("sidebar_group", false)) EXPECT_EQ(row["sidebar_child_count"], 0);
    ASSERT_EQ(move("session:normal", "loop:daily", "inside").status_code, 200);
    EXPECT_EQ(get()["total"], 2);
}

TEST_F(SidebarSessionsHttp, NoWorkspaceIsIsolatedAndLiveOriginsArePreserved) {
    record("workspace-run", "daily");
    SessionOptions options;
    options.no_workspace = true; options.loop_execution = true; options.loop_id = "detached";
    const auto first = registry->create(options);
    const auto second = registry->create(options);
    ASSERT_NE(first, second);
    const auto marked = cpr::Post(cpr::Url{url("/api/session-batch")},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"action", "unread"}, {"items", json::array({
            {{"session_id", first}, {"no_workspace", true}}
        })}}.dump()});
    ASSERT_EQ(marked.status_code, 200) << marked.text;
    const auto response = cpr::Get(cpr::Url{url("/api/session-sidebar")},
        cpr::Parameters{{"expanded", "[\"loop:detached\"]"}}, cpr::Timeout{3000});
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto body = json::parse(response.text);
    EXPECT_EQ(body["total"], 1);
    ASSERT_EQ(body["sessions"].size(), 3u);
    for (const auto& row : body["sessions"]) EXPECT_TRUE(row["no_workspace"].get<bool>());
    EXPECT_EQ(body["sessions"][0]["attention_state"], "unread");
    for (const auto& row : body["sessions"]) {
        if (row.value("id", std::string{}) == first) EXPECT_EQ(row["manual_unread"], true);
    }
    const auto collapsed = cpr::Get(cpr::Url{url("/api/session-sidebar")});
    ASSERT_EQ(collapsed.status_code, 200);
    const auto group = json::parse(collapsed.text)["sessions"][0];
    EXPECT_EQ(group["attention_state"], "unread");
    // 场景:最新一次执行正在运行(已在注册表里)且不属于任何工作区。期望:组头带的
    // 完整行如实标 active 和 no_workspace,前端据此直接接实时连接,不必再走恢复。
    const auto& latest = group["sidebar_latest_session"];
    EXPECT_EQ(latest["id"], group["sidebar_latest_session_id"]);
    EXPECT_TRUE(latest["id"] == first || latest["id"] == second);
    EXPECT_TRUE(latest["active"].get<bool>());
    EXPECT_TRUE(latest["no_workspace"].get<bool>());
    EXPECT_FALSE(group["active"].get<bool>());
    for (const auto& member : group["sidebar_members"]) {
        if (member.value("id", std::string{}) == first) EXPECT_EQ(member["manual_unread"], true);
    }
    EXPECT_EQ(get()["total"], 1);
}

// 触发场景:手机连接模块取会话总览。
// 期望行为:项目与「任务」各成一组,行与电脑侧栏接口给出的完全相同(顺序、定时任务分组、
// 置顶),手机不另有一套筛选;每组的行数上限按顶层行算。
TEST_F(SidebarSessionsHttp, OutlineMirrorsTheSidebarOfEveryGroup) {
    record("a-old"); record("b-new"); record("run-1", "nightly"); record("run-2", "nightly");
    store_task("task-1"); store_task("task-2");
    // 每行带「这一刻」的时间戳,前后两次取的不会相同,比较前去掉。
    const std::function<json(json)> still = [&still](json value) {
        if (value.is_object()) value.erase("timestamp_ms");
        if (value.is_structured()) for (auto& item : value) item = still(item);
        return value;
    };
    const auto outline = still(server->session_outline(10));
    ASSERT_EQ(outline.size(), 2u);
    EXPECT_EQ(outline[0]["workspace_hash"], compute_cwd_hash(cwd));
    EXPECT_FALSE(outline[0]["no_workspace"].get<bool>());
    EXPECT_EQ(outline[0]["sessions"], still(get({{"limit", "10"}})["sessions"]));
    EXPECT_TRUE(outline[1]["no_workspace"].get<bool>());
    EXPECT_EQ(outline[1]["sessions"], still(tasks({{"limit", "10"}})["sessions"]));
    const auto grouped = std::count_if(outline[0]["sessions"].begin(), outline[0]["sessions"].end(),
        [](const json& row) { return row.value("sidebar_group", false); });
    EXPECT_EQ(grouped, 1);

    const auto short_outline = server->session_outline(1);
    EXPECT_EQ(short_outline[1]["sessions"].size(), 1u);
    EXPECT_TRUE(short_outline[1]["has_more"].get<bool>());
}

// 触发场景:手机按「分组 + 会话 id」打开会话。
// 期望行为:只在它自己的分组里找得到;拿项目的 hash 去要一个「任务」会话、拿不认识的项目去要
// 会话都得不到 —— 授权是按分组给的,串组就等于绕过授权。
TEST_F(SidebarSessionsHttp, OutlinedSessionIsOnlyFoundInItsOwnGroup) {
    record("project-session");
    store_task("task-1");
    const auto hash = compute_cwd_hash(cwd);
    ASSERT_TRUE(server->outlined_session(hash, "project-session"));
    EXPECT_EQ(server->outlined_session(hash, "project-session")->cwd, cwd);
    ASSERT_TRUE(server->outlined_session("", "task-1"));
    EXPECT_FALSE(server->outlined_session("", "project-session"));
    EXPECT_FALSE(server->outlined_session(hash, "task-1"));
    EXPECT_FALSE(server->outlined_session("0123456789abcdef", "project-session"));
    EXPECT_FALSE(server->outlined_session(hash, ""));
}

// 触发场景:用户在手机上打开了一个电脑上还显示未读点的会话。
// 期望行为:电脑侧栏里它变成已读。
TEST_F(SidebarSessionsHttp, ReadingOnThePhoneClearsTheDesktopUnreadDot) {
    store_task("task-1");
    mark_task_unread("task-1");
    ASSERT_EQ(tasks()["sessions"][0]["attention_state"], "unread");
    const auto meta = server->outlined_session("", "task-1");
    ASSERT_TRUE(meta);
    server->mark_outlined_session_read("", "task-1", meta->cwd);
    EXPECT_EQ(tasks()["sessions"][0]["attention_state"], "read");
}

// 场景:侧栏每 5 秒取一次列表。页面带上它上次拿到的内容指纹(if_revision)再来取:
// 先是内容没变;然后一个会话被改了名;另外用一个对不上的指纹、以及拖动分组的
// POST 请求各试一次。
// 期望:每份完整结果都带 16 位的 revision;指纹对得上时只回 {unchanged, revision},
// 不带会话行;内容变了(改名)就回完整结果,指纹也换了;指纹对不上回完整结果;
// POST 永远回完整结果(它改了布局,页面要拿结果去替换)。
// 回归:无工作区会话几千个时,这份列表有几 MB,原来每 5 秒整份重传一次。
TEST_F(SidebarSessionsHttp, UnchangedListIsAnsweredWithItsRevisionOnly) {
    record("alpha"); record("beta"); record("run-1", "daily");
    const auto first = get();
    ASSERT_TRUE(first.contains("revision"));
    const auto revision = first["revision"].get<std::string>();
    EXPECT_EQ(revision.size(), 16u);
    EXPECT_EQ(first["sessions"].size(), 3u);
    EXPECT_EQ(get()["revision"], revision) << "same content, same fingerprint";

    const auto unchanged = get({{"if_revision", revision}});
    EXPECT_EQ(unchanged, (json{{"unchanged", true}, {"revision", revision}}));

    SessionMeta renamed;
    renamed.id = "alpha"; renamed.cwd = cwd; renamed.title = "alpha renamed";
    renamed.created_at = "alpha"; renamed.updated_at = "alpha";
    const auto directory = SessionStorage::get_project_dir(cwd);
    ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory, "alpha"), renamed));
    const auto changed = get({{"if_revision", revision}});
    EXPECT_FALSE(changed.contains("unchanged"));
    ASSERT_EQ(changed["sessions"].size(), 3u);
    EXPECT_NE(changed["revision"], revision);
    bool saw_new_title = false;
    for (const auto& row : changed["sessions"]) saw_new_title = saw_new_title || row.value("title", "") == "alpha renamed";
    EXPECT_TRUE(saw_new_title);

    EXPECT_EQ(get({{"if_revision", "0000000000000000"}})["sessions"].size(), 3u);
    // 不同的参数是不同的一份结果:展开分组后多出执行记录,指纹不同。
    const auto expanded = get({{"expanded", "[\"loop:daily\"]"}, {"if_revision", changed["revision"].get<std::string>()}});
    EXPECT_FALSE(expanded.contains("unchanged"));

    const auto moved = cpr::Post(cpr::Url{url(endpoint())}, cpr::Parameters{{"if_revision", changed["revision"].get<std::string>()}},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"source", "session:beta"}, {"target", "session:alpha"}, {"placement", "before"}}.dump()},
        cpr::Timeout{3000});
    ASSERT_EQ(moved.status_code, 200) << moved.text;
    EXPECT_TRUE(json::parse(moved.text).contains("sessions"));
}

// 场景:三个无工作区会话躺在磁盘上(每个会话一个工作目录、一个项目目录),没有一个
// 在运行。取「任务」列表;然后其中一个被归档(本进程经 SessionStorage::write_meta
// 写的 meta);再拿一个不存在的会话 id、和一个工作区会话的 id 去取历史记录。
// 期望:列表里是三个会话,归档之后下一次取就只剩两个(本进程的改动不用等轮到);
// 不存在的 id 和工作区会话的 id 都不会被当成无工作区会话(404 / 正常返回工作区记录),
// 而且这两次查询都不需要把每个无工作区目录探一遍。
TEST_F(SidebarSessionsHttp, NoWorkspaceTasksOnDiskAreListedAndFollowOwnChanges) {
    const auto task_dir = [this](const std::string& id) {
        const auto task_cwd = (std::filesystem::path(cache) / id).string();
        std::filesystem::create_directories(task_cwd);
        return std::pair<std::string, std::string>{task_cwd, SessionStorage::get_project_dir(task_cwd)};
    };
    const auto put_task = [&](const std::string& id, bool archived) {
        const auto [task_cwd, directory] = task_dir(id);
        SessionMeta meta;
        meta.id = id; meta.cwd = task_cwd; meta.title = id; meta.no_workspace = true;
        meta.created_at = id; meta.updated_at = id; meta.archived = archived;
        std::filesystem::create_directories(directory);
        ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory, id), meta));
    };
    put_task("task-1", false); put_task("task-2", false); put_task("task-3", false);
    record("workspace-session");
    const auto tasks = [this] {
        const auto response = cpr::Get(cpr::Url{url("/api/session-sidebar")}, cpr::Timeout{3000});
        EXPECT_EQ(response.status_code, 200) << response.text;
        return json::parse(response.text);
    };
    auto page = tasks();
    EXPECT_EQ(page["total"], 3);
    ASSERT_EQ(page["sessions"].size(), 3u);
    for (const auto& row : page["sessions"]) EXPECT_TRUE(row["no_workspace"].get<bool>());

    put_task("task-2", true);
    page = tasks();
    EXPECT_EQ(page["total"], 2);
    for (const auto& row : page["sessions"]) EXPECT_NE(row["id"], "task-2");

    EXPECT_EQ(cpr::Get(cpr::Url{url("/api/sessions/no-such-session/messages")},
                       cpr::Parameters{{"limit", "20"}}, cpr::Timeout{3000}).status_code, 404);
    const auto compat = cpr::Get(cpr::Url{url("/api/sessions")}, cpr::Timeout{3000});
    ASSERT_EQ(compat.status_code, 200) << compat.text;
    int listed_tasks = 0;
    for (const auto& row : json::parse(compat.text)) listed_tasks += row.value("no_workspace", false) ? 1 : 0;
    EXPECT_EQ(listed_tasks, 2) << "the compatibility list reads the same cached tasks";
}

TEST_F(SidebarSessionsHttp, PinnedRepresentativeDoesNotConsumeRootSlotsOrHideHistory) {
    record("run-1", "daily"); record("run-2", "daily"); record("run-3", "daily");
    for (int i = 0; i < 6; ++i) record("normal-" + std::to_string(i));
    const auto pin_path = std::filesystem::path(SessionStorage::get_project_dir(cwd)) / "pinned_sessions.json";
    std::string error;
    ASSERT_TRUE(session_pins::write_pinned_sessions_state(pin_path, {{"run-3"}}, &error)) << error;
    auto page = get({{"limit", "5"}, {"expanded", "[\"loop:daily\"]"}});
    EXPECT_EQ(page["total"], 7);
    EXPECT_EQ(page["visible_roots"], 5);
    EXPECT_EQ(page["sessions"].size(), 8u); // Five roots, two executions, one pin.
    EXPECT_EQ(page["sessions"][0]["sidebar_latest_session_id"], "run-2");
    EXPECT_EQ(page["sessions"][1]["id"], "run-2");
    EXPECT_EQ(page["sessions"][2]["id"], "run-1");
    EXPECT_EQ(page["sessions"].back()["id"], "run-3");
    EXPECT_FALSE(page["sessions"].back().contains("sidebar_parent_key"));
}

TEST_F(SidebarSessionsHttp, SingleExecutionMovesAsALeaf) {
    record("run-1", "daily"); record("receiver", "other");
    EXPECT_EQ(move("loop:daily", "loop:other", "inside").status_code, 409);
    auto response = move("session:run-1", "loop:other", "inside");
    ASSERT_EQ(response.status_code, 200) << response.text;
    const auto moved = json::parse(response.text);
    EXPECT_EQ(moved["total"], 1);
    ASSERT_EQ(moved["sessions"].size(), 3u);
    EXPECT_EQ(moved["sessions"][2]["sidebar_key"], "session:run-1");
    record("run-2", "daily");
    auto page = get({{"expanded", "[\"loop:other\"]"}});
    EXPECT_EQ(page["total"], 2);
    ASSERT_EQ(page["sessions"].size(), 4u);
    EXPECT_EQ(page["sessions"][0]["sidebar_latest_session_id"], "run-2");
}

TEST_F(SidebarSessionsHttp, GroupUsesTaskNameLatestTimeAndUnreadAcrossAllMembers) {
    loop::LoopDefinition definition;
    definition.id = "daily";
    definition.name = "Daily briefing";
    definition.prompt = "Inspect only";
    definition.model_name = "fixture";
    definition.workspace_cwd = cwd;
    definition.workspace_hash = compute_cwd_hash(cwd);
    definition.schedule.kind = loop::ScheduleKind::Once;
    definition.schedule.once_at_ms = 10'000;
    const auto task = loops.create_loop(definition, 1'000);
    ASSERT_TRUE(task.has_value());
    record("run-1", "daily"); record("run-2", "daily"); record("normal");
    const auto directory = std::filesystem::path(SessionStorage::get_project_dir(cwd));
    {
        std::ofstream out(directory / "session_read_state.json", std::ios::binary);
        out << json{{"sessions", {{"run-1", {{"read_cursor", 1}, {"update_cursor", 2}}}}}}.dump();
    }
    auto old = SessionStorage::read_meta(SessionStorage::meta_path(directory.string(), "run-1"));
    old.title = "Changed old conversation"; old.updated_at = "zzzz";
    ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory.string(), "run-1"), old));
    auto page = get();
    const auto header = page["sessions"][0];
    EXPECT_EQ(header["title"], "Daily briefing");
    EXPECT_EQ(header["sidebar_latest_session_id"], "run-2");
    EXPECT_EQ(header["updated_at"], "run-2");
    EXPECT_EQ(header["attention_state"], "unread");
    EXPECT_FALSE(header["busy"].get<bool>());
    EXPECT_FALSE(header["active"].get<bool>());
    // 组里两次运行,只有未读的 run-1 带状态;已读的 run-2 不列,但个数里有它。
    EXPECT_EQ(header["sidebar_child_count"], 2);
    ASSERT_EQ(header["sidebar_members"].size(), 1u);
    EXPECT_EQ(header["sidebar_members"][0]["id"], "run-1");
    auto renamed = *task; renamed.name = "Renamed task";
    ASSERT_TRUE(loops.update_loop(task->id, renamed, 2'000).has_value());
    EXPECT_EQ(get()["sessions"][0]["title"], "Renamed task");
    const auto response = move("session:run-2", "session:normal", "before");
    ASSERT_EQ(response.status_code, 200) << response.text;
    page = get({{"expanded", "[\"loop:daily\"]"}});
    for (const auto& row : page["sessions"]) if (row.value("sidebar_group", false)) {
        EXPECT_EQ(row["id"], header["id"]);
        EXPECT_EQ(row["title"], "Renamed task");
        EXPECT_EQ(row["sidebar_latest_session_id"], "run-1");
    }
}

// 场景:定时任务跑了两次,第一次正常完成,第二次模型请求失败;另一个任务的唯一一次运行
// 停在等用户确认。侧栏「任务」列表里分组行和展开后的每一行左侧都有状态点。
// 期望:分组行按最新那次运行带 loop_run_attention=failed;展开后只有失败的那一行带,完成
// 的那一行不带;只跑过一次的任务(也是分组行)带 waiting_user;普通会话没有这个字段。之后再跑一次
// 并完成,分组行的红点就消失(只反映当前问题)。
TEST_F(SidebarSessionsHttp, LoopRowsCarryAttentionOfTheirRun) {
    const auto make_task = [this](const std::string& id) {
        loop::LoopDefinition definition;
        definition.id = id;
        definition.name = id;
        definition.prompt = "Inspect only";
        definition.model_name = "fixture";
        definition.workspace_cwd = cwd;
        definition.workspace_hash = compute_cwd_hash(cwd);
        definition.schedule.kind = loop::ScheduleKind::Once;
        definition.schedule.once_at_ms = 10'000;
        const auto task = loops.create_loop(definition, 1'000);
        EXPECT_TRUE(task.has_value());
        return task ? task->id : std::string{};
    };
    const auto run_session = [this](const std::string& session, const std::string& task,
                                    std::int64_t now, loop::RunStatus status) {
        const auto claim = loops.claim_now(task, now, "owner");
        EXPECT_TRUE(claim.run.has_value());
        EXPECT_TRUE(loops.update_run_state(claim.run->id, status, now + 1, {}, session));
        SessionMeta meta;
        meta.id = session; meta.cwd = cwd; meta.title = session;
        meta.created_at = session; meta.updated_at = session;
        meta.loop_id = task; meta.loop_run_id = claim.run->id;
        const auto directory = SessionStorage::get_project_dir(cwd);
        std::filesystem::create_directories(directory);
        EXPECT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory, session), meta));
    };
    const auto daily = make_task("daily");
    const auto review = make_task("review");
    run_session("run-a1", daily, 2'000, loop::RunStatus::Completed);
    run_session("run-a2", daily, 3'000, loop::RunStatus::Failed);
    run_session("run-b1", review, 4'000, loop::RunStatus::WaitingUser);
    record("normal");

    const auto find = [](const json& page, const std::string& id) {
        for (const auto& row : page["sessions"]) if (row["id"] == id) return row;
        return json();
    };
    auto page = get({{"expanded", "[\"loop:daily\"]"}});
    for (const char* id : {"sidebar-group:loop:daily", "sidebar-group:loop:review", "run-a1", "run-a2", "normal"}) {
        ASSERT_TRUE(find(page, id).is_object()) << id << " missing: " << page.dump();
    }
    const auto group = find(page, "sidebar-group:loop:daily");
    EXPECT_EQ(group["sidebar_latest_session_id"], "run-a2");
    EXPECT_EQ(group.value("loop_run_attention", ""), "failed");
    EXPECT_EQ(find(page, "run-a2").value("loop_run_attention", ""), "failed");
    EXPECT_FALSE(find(page, "run-a1").contains("loop_run_attention"));
    // 只跑过一次的任务也显示成分组行,看它唯一那次运行。
    EXPECT_EQ(find(page, "sidebar-group:loop:review").value("loop_run_attention", ""), "waiting_user");
    EXPECT_FALSE(find(page, "normal").contains("loop_run_attention"));

    run_session("run-a3", daily, 5'000, loop::RunStatus::Completed);
    page = get();
    const auto refreshed = find(page, "sidebar-group:loop:daily");
    ASSERT_TRUE(refreshed.is_object()) << page.dump();
    EXPECT_EQ(refreshed["sidebar_latest_session_id"], "run-a3");
    EXPECT_FALSE(refreshed.contains("loop_run_attention")) << refreshed.dump();
}

// 场景:一个项目登记时用的路径写法和它的真实路径不一样(这里是多了一段 "sub/..";
// 用户机器上常见的是 junction、subst、映射的网络盘)。项目里有 3 个会话,之后用户
// 把项目文件夹整个删了,侧栏里这个项目还留着。
// 期望:工作区列表把它标成 available=false;它的会话列表照常返回那 3 个会话,
// 归档其中一个也能成功(操作找得到文件)。
// 回归:项目目录的 hash 只在路径存在时才做规范化。文件夹一删,同一个路径字符串
// 算出的是另一个 hash,列表去读一个不存在的目录 —— 残留的项目展开后是空的,
// 对里面的会话做任何操作都报找不到。
TEST_F(SidebarSessionsHttp, WorkspaceWhoseFolderWasDeletedStillListsItsSessions) {
    const std::string real = home.workspace_cwd("drift");
    std::filesystem::create_directories(std::filesystem::u8path(real) / "sub");
    const std::string registered_cwd = real + "/sub/..";
    const auto workspace = workspaces.register_new(projects, registered_cwd);
    const auto hash = workspace.hash;
    ASSERT_EQ(hash, compute_cwd_hash(real)); // 文件夹还在时,两种写法是同一个项目
    const auto directory = SessionStorage::get_project_dir(registered_cwd);
    for (const std::string id : {"run-1", "run-2", "run-3"}) {
        SessionMeta meta;
        meta.id = id; meta.cwd = registered_cwd; meta.title = id;
        meta.created_at = id; meta.updated_at = id;
        ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory, id), meta));
    }

    std::filesystem::remove_all(std::filesystem::u8path(real));
    ASSERT_FALSE(std::filesystem::exists(std::filesystem::u8path(real)));
    ASSERT_NE(compute_cwd_hash(registered_cwd), hash); // 删掉之后按路径重算已经对不上了

    const auto listing = cpr::Get(cpr::Url{url("/api/workspaces")}, cpr::Timeout{3000});
    ASSERT_EQ(listing.status_code, 200) << listing.text;
    bool found = false;
    for (const auto& item : json::parse(listing.text)) {
        if (item["hash"] != hash) continue;
        found = true;
        EXPECT_FALSE(item["available"].get<bool>());
    }
    EXPECT_TRUE(found);

    const auto sidebar = [&] {
        const auto response = cpr::Get(
            cpr::Url{url("/api/workspaces/" + hash + "/session-sidebar")}, cpr::Timeout{3000});
        EXPECT_EQ(response.status_code, 200) << response.text;
        return json::parse(response.text);
    };
    auto page = sidebar();
    EXPECT_EQ(page["total"], 3);
    ASSERT_EQ(page["sessions"].size(), 3u);
    EXPECT_EQ(page["sessions"][0]["id"], "run-3");

    const auto archived = cpr::Put(
        cpr::Url{url("/api/workspaces/" + hash + "/sessions/run-2/archive")}, cpr::Timeout{3000});
    EXPECT_EQ(archived.status_code, 200) << archived.text;
    page = sidebar();
    EXPECT_EQ(page["total"], 2);
    EXPECT_TRUE(SessionStorage::read_meta(SessionStorage::meta_path(directory, "run-2")).archived);
}

// 场景:「任务」分区按页取(limit=5),磁盘上有 8 个任务和一个定时任务分组(两次运行),
// 另有一个正在内存里的任务。排在这一页后面的任务里:task-2 被标成未读,分组里的一次
// 运行被标成未读,内存里的那个任务没有未读。然后把同样排在页外的 task-1 也标成未读。
// 期望:
//   - 这一页只有 5 行,total 是全部顶层行数(8 + 1 个分组 + 1 个内存里的 = 10);
//   - overflow 只列页外「未读的」和「在内存里的」:task-2、那个分组(只带未读的那次
//     运行)、内存里的任务(active 为真),每条带它在整个列表里的位置 sidebar_rank;
//     页外已读、不在内存里的任务(task-3、task-1)不出现;
//   - overflow 的行只有状态,没有标题;
//   - 页外的 task-1 变成未读后,这一页的 5 行一个字没变,但内容指纹必须变 —— 否则
//     定时刷新带着旧指纹来问,只会得到一句「没变」,分区标题上的未读点和任务栏角标
//     永远不知道它;
//   - 不分页(limit=0)时所有任务都有行,不需要也不带 overflow。
// 回归:任务分区原来每次取全部任务,所以页面知道每个任务的状态。无工作区会话没有
// 工作区那样的状态推送,按页取之后页外任务的未读和运行状态只能由这份列表带回来。
TEST_F(SidebarSessionsHttp, TasksBeyondThePageReportOnlyUnreadAndLiveOnes) {
    for (int i = 1; i <= 8; ++i) store_task("task-" + std::to_string(i));
    store_task("run-1", "nightly"); store_task("run-2", "nightly");
    SessionOptions options;
    options.no_workspace = true;
    const auto live = registry->create(options);
    mark_task_unread("task-2");
    mark_task_unread("run-1");

    auto page = tasks({{"limit", "5"}});
    EXPECT_EQ(page["total"], 10);
    EXPECT_TRUE(page["has_more"].get<bool>());
    EXPECT_EQ(row_ids(page["sessions"]),
              (std::vector<std::string>{"task-8", "task-7", "task-6", "task-5", "task-4"}));
    ASSERT_TRUE(page.contains("overflow"));
    std::map<std::string, json> beyond;
    for (const auto& row : page["overflow"]) beyond[row.value("id", std::string{})] = row;
    ASSERT_EQ(beyond.size(), 3u) << page["overflow"].dump();

    ASSERT_TRUE(beyond.count("task-2"));
    EXPECT_EQ(beyond["task-2"]["attention_state"], "unread");
    EXPECT_FALSE(beyond["task-2"]["active"].get<bool>());
    EXPECT_EQ(beyond["task-2"]["sidebar_key"], "session:task-2");
    EXPECT_EQ(beyond["task-2"]["sidebar_rank"], 6); // task-8..task-3 排在它前面
    EXPECT_TRUE(beyond["task-2"]["no_workspace"].get<bool>());
    EXPECT_FALSE(beyond["task-2"].contains("title"));

    ASSERT_TRUE(beyond.count("sidebar-group:loop:nightly"));
    const auto& group = beyond["sidebar-group:loop:nightly"];
    EXPECT_TRUE(group["sidebar_group"].get<bool>());
    EXPECT_EQ(group["attention_state"], "unread");
    EXPECT_EQ(group["sidebar_child_count"], 2);
    ASSERT_EQ(group["sidebar_members"].size(), 1u) << "only the unread run is listed";
    EXPECT_EQ(group["sidebar_members"][0]["id"], "run-1");

    ASSERT_TRUE(beyond.count(live));
    EXPECT_TRUE(beyond[live]["active"].get<bool>());
    EXPECT_NE(beyond[live]["attention_state"], "unread");

    const auto revision = page["revision"].get<std::string>();
    EXPECT_EQ(tasks({{"limit", "5"}, {"if_revision", revision}}),
              (json{{"unchanged", true}, {"revision", revision}}));
    mark_task_unread("task-1");
    const auto changed = tasks({{"limit", "5"}, {"if_revision", revision}});
    ASSERT_FALSE(changed.contains("unchanged")) << "an unread task beyond the page must not hide behind 'unchanged'";
    EXPECT_EQ(row_ids(changed["sessions"]), row_ids(page["sessions"]));
    for (const auto& row : changed["sessions"]) EXPECT_EQ(row["attention_state"], "read");
    EXPECT_EQ(changed["overflow"].size(), 4u);

    const auto everything = tasks();
    EXPECT_EQ(everything["sessions"].size(), 10u);
    EXPECT_FALSE(everything.contains("overflow"));
    EXPECT_FALSE(everything["has_more"].get<bool>());
    // 工作区的列表不带 overflow:工作区有状态推送,页面不靠列表知道页外会话的状态。
    for (int i = 0; i < 7; ++i) record("session-" + std::to_string(i));
    EXPECT_FALSE(get({{"limit", "5"}}).contains("overflow"));
}

// 场景:一个定时任务已经跑了 40 次(都在磁盘上、都已读),其中第 7 次被标成未读;另有
// 一次运行正在内存里(刚启动,还没有未读)。侧栏取列表时这个分组是折叠的;然后展开它;
// 最后把未读的那次标成已读。
// 期望:
//   - 分组那一行的 sidebar_members 只有两条:未读的那次和在内存里的那次;其余 39 次
//     已读、不在内存里的运行不列。组里一共多少次运行看 sidebar_child_count(41);
//   - 组头照常是未读;展开后 41 次运行各有自己的行,组头带的成员状态仍只有那两条;
//   - 未读的那次读掉之后,只剩在内存里的那一条,组头变回已读。
// 回归:原来组头带着组里每一次运行的状态(每次约 0.3 KB,每条还要到会话注册表里查
// 一次)。一个定时任务跑过两千六百次、分组排在第一页时,只取 5 行的结果仍有约 770 KB,
// 每 5 秒一次。页面用这份成员状态只做三件事:算组头是否未读、未读定位、任务栏角标,
// 已读且不会自己变的运行对这三件事都没有贡献。
TEST_F(SidebarSessionsHttp, GroupRowCarriesOnlyUnreadAndLiveRuns) {
    for (int i = 10; i < 50; ++i) store_task("run-" + std::to_string(i), "nightly");
    SessionOptions options;
    options.no_workspace = true; options.loop_execution = true; options.loop_id = "nightly";
    const auto live = registry->create(options);
    mark_task_unread("run-16");

    auto page = tasks({{"limit", "5"}});
    EXPECT_EQ(page["total"], 1);
    ASSERT_EQ(page["sessions"].size(), 1u);
    const auto header = page["sessions"][0];
    EXPECT_EQ(header["id"], "sidebar-group:loop:nightly");
    EXPECT_EQ(header["sidebar_child_count"], 41);
    EXPECT_EQ(header["attention_state"], "unread");
    std::map<std::string, json> listed;
    for (const auto& member : header["sidebar_members"]) listed[member.value("id", std::string{})] = member;
    ASSERT_EQ(listed.size(), 2u) << header["sidebar_members"].dump();
    ASSERT_TRUE(listed.count("run-16"));
    EXPECT_EQ(listed["run-16"]["attention_state"], "unread");
    ASSERT_TRUE(listed.count(live));
    EXPECT_NE(listed[live]["attention_state"], "unread");

    page = tasks({{"limit", "5"}, {"expanded", "[\"loop:nightly\"]"}});
    EXPECT_EQ(page["sessions"].size(), 42u); // 组头加 41 次运行
    EXPECT_EQ(page["sessions"][0]["sidebar_members"].size(), 2u);

    mark_task("run-16", "read");
    const auto read = tasks({{"limit", "5"}})["sessions"][0];
    EXPECT_EQ(read["attention_state"], "read");
    ASSERT_EQ(read["sidebar_members"].size(), 1u);
    EXPECT_EQ(read["sidebar_members"][0]["id"], live);
    EXPECT_EQ(read["sidebar_child_count"], 41);
}

// 场景:6 个会话,用户手动把最旧的 a 拖到了最前面(存盘的顺序是 a f e d c b)。
// 页面把排序方式换成「最近更新」并按页取(sort=recent&limit=5);在这个排序方式下又
// 发生了一次拖动(c 拖到 e 前面);再定位到不在第一页的 a;最后换回手动排序。
// 期望:
//   - sort=recent 的第一页是更新时间最新的 5 个(f e d c b),sidebar_rank 按这个顺序
//     从 0 排起;不带 sort 时仍是手动顺序(a f e d c);
//   - 「最近更新」下的拖动照常存进手动顺序(a f c e d b),返回的这一页仍按更新时间排;
//     存盘的手动顺序不能因为当时显示的是「最近更新」而丢掉 —— a 仍在最前面;
//   - 定位(reveal)按当前显示的顺序算页数:a 在「最近更新」里排第 6,要展开到 10 行
//     才看得到;在手动顺序里它排第 1,不用多展开。
// 回归:排序原来只在页面上做(对已加载的行重排),取的是全部任务所以没问题。按页取
// 之后,服务端切出来的第一页必须和页面显示的顺序是同一个,否则「最近更新」显示的
// 只是手动顺序前 5 个的重排,真正最近更新的任务不在列表里。
TEST_F(SidebarSessionsHttp, RecentSortPagesByUpdateTimeAndKeepsTheManualOrder) {
    for (const std::string id : {"a", "b", "c", "d", "e", "f"}) record(id);
    ASSERT_EQ(move("session:a", "session:f", "before").status_code, 200);
    const std::vector<std::string> manual_first_page{"a", "f", "e", "d", "c"};
    const std::vector<std::string> recent_first_page{"f", "e", "d", "c", "b"};
    EXPECT_EQ(row_ids(get({{"limit", "5"}})["sessions"]), manual_first_page);

    auto page = get({{"limit", "5"}, {"sort", "recent"}});
    EXPECT_EQ(row_ids(page["sessions"]), recent_first_page);
    EXPECT_EQ(page["total"], 6);
    EXPECT_TRUE(page["has_more"].get<bool>());
    for (std::size_t index = 0; index < page["sessions"].size(); ++index) {
        EXPECT_EQ(page["sessions"][index]["sidebar_rank"], index);
    }

    const auto moved = cpr::Post(cpr::Url{url(endpoint())}, cpr::Parameters{{"limit", "5"}, {"sort", "recent"}},
        cpr::Header{{"Content-Type", "application/json"}},
        cpr::Body{json{{"source", "session:c"}, {"target", "session:e"}, {"placement", "before"}}.dump()},
        cpr::Timeout{3000});
    ASSERT_EQ(moved.status_code, 200) << moved.text;
    EXPECT_EQ(row_ids(json::parse(moved.text)["sessions"]), recent_first_page);
    EXPECT_EQ(row_ids(get()["sessions"]), (std::vector<std::string>{"a", "f", "c", "e", "d", "b"}));

    page = get({{"limit", "5"}, {"sort", "recent"}, {"reveal", "a"}});
    EXPECT_EQ(page["visible_roots"], 6);
    EXPECT_FALSE(page["has_more"].get<bool>());
    EXPECT_EQ(page["sessions"].back()["id"], "a");
    EXPECT_EQ(get({{"limit", "5"}, {"reveal", "a"}})["visible_roots"], 5);
}
} // namespace

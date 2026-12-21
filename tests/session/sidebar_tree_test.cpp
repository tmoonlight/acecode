#include <gtest/gtest.h>

#include "session/session_load_metrics.hpp"
#include "session/sidebar_tree.hpp"
#include "utils/joining_thread.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <vector>

namespace {
using namespace acecode;
using nlohmann::json;

json row(const std::string& id, const std::string& loop = {}, const std::string& created = {}) {
    return {{"id", id}, {"created_at", created.empty() ? id : created}, {"updated_at", id},
            {"loop_execution", {{"loop_id", loop}}}};
}

TEST(SidebarTree, BatchKeepsOrderForBeforeAfterAndInsideAcrossReload) {
    const auto records = json::array({row("1", "a"), row("2", "a"), row("3", "b"), row("normal")});
    for (const auto& placement : {"before", "after", "inside"}) {
        json layout;
        auto tree = build_sidebar_tree(records, layout);
        std::string error;
        ASSERT_TRUE(move_sidebar_nodes(tree, layout, {"session:2", "session:1"}, "loop:b", placement, error));
        tree = build_sidebar_tree(records, layout);
        const auto& siblings = std::string(placement) == "inside" ? tree.nodes.at("loop:b").children : tree.roots;
        auto first = std::find(siblings.begin(), siblings.end(), "session:2");
        ASSERT_NE(first, siblings.end());
        ASSERT_NE(first + 1, siblings.end());
        EXPECT_EQ(*(first + 1), "session:1");
        if (std::string(placement) == "after") EXPECT_EQ(*(first - 1), "loop:b");
    }
}

TEST(SidebarTree, InvalidBatchDoesNotPartiallyChangeTreeOrLayout) {
    const auto records = json::array({row("1", "a"), row("2", "a"), row("3", "b"), row("normal")});
    json layout;
    auto tree = build_sidebar_tree(records, layout);
    const auto roots = tree.roots;
    const auto children = tree.nodes.at("loop:a").children;
    std::string error;
    for (const auto& sources : std::vector<std::vector<std::string>>{
        {}, {"session:1", "missing"}, {"session:1", "session:1"},
        {"session:1", "loop:b"}, {"session:1", "loop:a"},
        {"session:normal", "loop:a"},
    }) {
        EXPECT_FALSE(move_sidebar_nodes(tree, layout, sources, "loop:b", "inside", error));
        EXPECT_TRUE(layout.is_null());
        EXPECT_EQ(tree.roots, roots);
        EXPECT_EQ(tree.nodes.at("loop:a").children, children);
        EXPECT_TRUE(tree.nodes.at("session:normal").parent.empty());
    }
}

TEST(SidebarTree, BatchIntoDetachedRunCreatesOnlyOneManualGroup) {
    const auto records = json::array({row("1"), row("2"), row("run", "a"), row("normal")});
    json layout;
    auto tree = build_sidebar_tree(records, layout);
    std::string error;
    ASSERT_TRUE(move_sidebar_node(tree, layout, "session:run", "session:normal", "before", error));
    ASSERT_TRUE(move_sidebar_nodes(tree, layout, {"session:2", "session:1"}, "session:run", "inside", error));
    tree = build_sidebar_tree(records, layout);
    EXPECT_EQ(tree.nodes.at("group:run").children,
              (std::vector<std::string>{"session:run", "session:2", "session:1"}));
}

TEST(SidebarTree, LatestCreatedRunRepresentsGroupEvenWhenOlderRunWasUpdated) {
    auto old = row("old", "daily", "2026-10-11");
    old["updated_at"] = "2026-10-14";
    auto tree = build_sidebar_tree(json::array({old, row("new", "daily", "2026-10-13"), row("normal")}), {});
    EXPECT_EQ(tree.roots.size(), 2u);
    EXPECT_EQ(tree.nodes.at("loop:daily").session_id, "new");
    EXPECT_TRUE(tree.nodes.at("loop:daily").group);
    EXPECT_EQ(tree.nodes.at("loop:daily").children, (std::vector<std::string>{"session:new", "session:old"}));
}

TEST(SidebarTree, DetachedRunStaysOutsideAfterReloadAndNewRun) {
    json records = json::array({row("1", "daily"), row("2", "daily"), row("normal")});
    json layout;
    auto tree = build_sidebar_tree(records, layout);
    std::string error;
    ASSERT_TRUE(move_sidebar_node(tree, layout, "session:1", "session:normal", "before", error));
    records.push_back(row("3", "daily"));
    tree = build_sidebar_tree(records, layout);
    EXPECT_TRUE(tree.nodes.at("session:1").parent.empty());
    EXPECT_EQ(tree.nodes.at("loop:daily").session_id, "3");
    EXPECT_EQ(tree.nodes.at("loop:daily").children, (std::vector<std::string>{"session:3", "session:2"}));
}

TEST(SidebarTree, LeafCanMoveBetweenGroupsAndSiblingOrderSurvivesReload) {
    auto records = json::array({row("1", "a"), row("2", "a"), row("3", "b"), row("4", "b")});
    json layout;
    auto tree = build_sidebar_tree(records, layout);
    std::string error;
    ASSERT_TRUE(move_sidebar_node(tree, layout, "session:1", "loop:b", "inside", error));
    ASSERT_TRUE(move_sidebar_node(tree, layout, "session:1", "session:3", "before", error));
    tree = build_sidebar_tree(records, layout);
    EXPECT_EQ(tree.nodes.at("session:1").parent, "loop:b");
    EXPECT_EQ(tree.nodes.at("loop:b").children, (std::vector<std::string>{"session:4", "session:1", "session:3"}));
}

TEST(SidebarTree, ParentMovesAsGroupButCannotBecomeAChild) {
    auto tree = build_sidebar_tree(json::array({row("1", "a"), row("2", "a"), row("3", "b"), row("4", "b")}), {});
    json layout;
    std::string error;
    ASSERT_TRUE(move_sidebar_node(tree, layout, "loop:a", "loop:b", "before", error));
    EXPECT_EQ(tree.roots.front(), "loop:a");
    EXPECT_EQ(tree.nodes.at("loop:a").children.size(), 2u);
    const auto saved = layout;
    EXPECT_FALSE(move_sidebar_node(tree, layout, "loop:a", "loop:b", "inside", error));
    EXPECT_FALSE(move_sidebar_node(tree, layout, "loop:a", "session:3", "before", error));
    EXPECT_FALSE(move_sidebar_node(tree, layout, "session:1", "session:3", "inside", error));
    EXPECT_EQ(layout, saved);
}

TEST(SidebarTree, OrdinaryRowsCannotAcceptChildrenButCanMoveIntoScheduledRoot) {
    auto records = json::array({row("1"), row("2"), row("3", "daily")});
    json layout;
    auto tree = build_sidebar_tree(records, layout);
    std::string error;
    ASSERT_TRUE(move_sidebar_node(tree, layout, "session:1", "session:2", "before", error));
    const auto saved = layout;
    const auto roots = tree.roots;
    EXPECT_FALSE(move_sidebar_node(tree, layout, "session:1", "session:2", "inside", error));
    EXPECT_EQ(error, "SIDEBAR_SCHEDULED_PARENT_ONLY");
    EXPECT_EQ(layout, saved);
    EXPECT_EQ(tree.roots, roots);
    EXPECT_TRUE(tree.nodes.at("session:2").children.empty());
    ASSERT_TRUE(move_sidebar_node(tree, layout, "session:1", "loop:daily", "inside", error));
    tree = build_sidebar_tree(records, layout);
    EXPECT_EQ(tree.nodes.at("session:1").parent, "loop:daily");
    EXPECT_TRUE(tree.nodes.at("loop:daily").scheduled);
}

TEST(SidebarTree, DetachedScheduledRootAcceptsChildrenAndMissingParentPromotesThem) {
    const auto records = json::array({row("1", "daily"), row("2", "daily"), row("normal")});
    json layout;
    auto tree = build_sidebar_tree(records, layout);
    std::string error;
    ASSERT_TRUE(move_sidebar_node(tree, layout, "session:1", "session:normal", "before", error));
    ASSERT_TRUE(move_sidebar_node(tree, layout, "session:normal", "session:1", "inside", error));
    tree = build_sidebar_tree(records, layout);
    EXPECT_EQ(tree.nodes.at("session:1").parent, "group:1");
    EXPECT_TRUE(tree.nodes.at("session:1").scheduled);
    EXPECT_EQ(tree.nodes.at("session:normal").parent, "group:1");
    EXPECT_TRUE(tree.nodes.at("group:1").group);
    EXPECT_EQ(tree.nodes.at("group:1").loop_id, "daily");
    tree = build_sidebar_tree(json::array({row("2", "daily"), row("normal")}), layout);
    EXPECT_TRUE(tree.nodes.at("session:normal").parent.empty());
}

TEST(SidebarTree, LegacyOrdinaryParentsPromoteTheirChildren) {
    const json layout = {{"parents", {{"session:1", "session:normal"}, {"session:2", "session:normal"}}}};
    const auto tree = build_sidebar_tree(json::array({row("1", "daily"), row("2"), row("normal")}), layout);
    EXPECT_EQ(tree.roots.size(), 3u);
    for (const auto& [key, node] : tree.nodes) {
        EXPECT_TRUE(node.parent.empty());
        EXPECT_TRUE(node.children.empty());
    }
    EXPECT_TRUE(tree.nodes.at("session:1").scheduled);
}

TEST(SidebarTree, RemovingRepresentativeAndInvalidLayoutsKeepAllSurvivors) {
    auto tree = build_sidebar_tree(json::array({row("1", "a"), row("2", "a")}), {});
    EXPECT_EQ(tree.nodes.at("loop:a").session_id, "2");
    tree = build_sidebar_tree(json::array({row("1", "a")}), {});
    EXPECT_EQ(tree.nodes.at("loop:a").session_id, "1");
    json layout = {{"parents", {{"session:1", "session:2"}, {"session:2", "session:1"}, {"session:3", "session:2"}}}};
    tree = build_sidebar_tree(json::array({row("1", "a"), row("2", "b"), row("3", "c")}), layout);
    EXPECT_EQ(std::count_if(tree.nodes.begin(), tree.nodes.end(), [](const auto& entry) { return !entry.second.group; }), 3);
    for (const auto& [key, node] : tree.nodes) {
        if (!node.parent.empty()) EXPECT_TRUE(tree.nodes.at(node.parent).parent.empty());
    }
}

TEST(SidebarTree, SingleExecutionCanBeAttachedWithoutCapturingFutureRuns) {
    auto records = json::array({row("1", "daily"), row("receiver", "other")});
    json layout;
    auto tree = build_sidebar_tree(records, layout);
    std::string error;
    EXPECT_FALSE(move_sidebar_node(tree, layout, "loop:daily", "loop:other", "inside", error));
    ASSERT_TRUE(move_sidebar_node(tree, layout, "session:1", "loop:other", "inside", error));
    EXPECT_EQ(tree.nodes.at("session:1").parent, "loop:other");
    records.push_back(row("2", "daily"));
    tree = build_sidebar_tree(records, layout);
    EXPECT_EQ(tree.nodes.at("loop:daily").session_id, "2");
    EXPECT_EQ(tree.nodes.at("session:1").parent, "loop:other");
    EXPECT_EQ(tree.nodes.at("loop:daily").children, std::vector<std::string>{"session:2"});
}

TEST(SidebarTree, LegacyScheduledParentBecomesAStableManualGroup) {
    const auto records = json::array({row("anchor", "daily"), row("child"), row("normal")});
    json layout = {{"parents", {{"session:anchor", ""}, {"session:child", "session:anchor"}, {"session:archived", "session:anchor"}}},
                   {"orders", {{"", json::array({"session:anchor", "session:normal"})}}}};
    auto tree = build_sidebar_tree(records, layout);
    EXPECT_EQ(tree.roots, (std::vector<std::string>{"group:anchor", "session:normal"}));
    EXPECT_EQ(tree.nodes.at("group:anchor").children.size(), 2u);
    EXPECT_EQ(tree.nodes.at("session:anchor").parent, "group:anchor");
    EXPECT_EQ(tree.nodes.at("session:child").parent, "group:anchor");
    std::string error;
    ASSERT_TRUE(move_sidebar_node(tree, layout, "session:anchor", "session:normal", "before", error));
    tree = build_sidebar_tree(records, layout);
    EXPECT_TRUE(tree.nodes.at("session:anchor").parent.empty());
    EXPECT_EQ(tree.nodes.at("group:anchor").children, std::vector<std::string>{"session:child"});
    EXPECT_EQ(layout["version"], 2);
    EXPECT_EQ(layout["parents"]["session:archived"], "group:anchor");
    auto restored = records;
    restored.push_back(row("archived"));
    tree = build_sidebar_tree(restored, layout);
    EXPECT_TRUE(tree.nodes.at("session:anchor").parent.empty());
    EXPECT_EQ(tree.nodes.at("session:archived").parent, "group:anchor");
}

TEST(SidebarTree, LatestExecutionCanDetachAndGroupKeepsItsIdentity) {
    const auto records = json::array({row("1", "daily"), row("2", "daily"), row("normal")});
    json layout;
    auto tree = build_sidebar_tree(records, layout);
    std::string error;
    ASSERT_TRUE(move_sidebar_node(tree, layout, "session:2", "session:normal", "before", error));
    tree = build_sidebar_tree(records, layout);
    EXPECT_EQ(tree.nodes.at("loop:daily").session_id, "1");
    EXPECT_EQ(tree.nodes.at("loop:daily").children, std::vector<std::string>{"session:1"});
    EXPECT_TRUE(tree.nodes.at("session:2").parent.empty());
}

TEST(SidebarTree, LayoutPersistenceAndMetadataCacheObserveUpdatesAndDeletion) {
    const auto dir = std::filesystem::temp_directory_path() / ("ace-sidebar-" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(dir);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); } } cleanup{dir};
    std::string error;
    const json layout = {{"parents", {{"session:1", ""}}}, {"orders", {{"", json::array({"session:1"})}}}};
    ASSERT_TRUE(write_sidebar_layout(dir / "sidebar_sessions.json", layout, error));
    EXPECT_EQ(read_sidebar_layout(dir / "sidebar_sessions.json"), layout);
    SessionMeta meta;
    meta.id = "one";
    meta.title = "before";
    const auto path = path_to_utf8(dir / "one.meta.json");
    ASSERT_TRUE(SessionStorage::write_meta(path, meta));
    SidebarMetadataCache cache;
    auto rows = cache.read({path_to_utf8(dir)});
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0].title, "before");
    meta.title = "after with a different size";
    ASSERT_TRUE(SessionStorage::write_meta(path, meta));
    rows = cache.read({path_to_utf8(dir)});
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0].title, meta.title);
    std::filesystem::remove(dir / "one.meta.json");
    EXPECT_TRUE(cache.read({path_to_utf8(dir)}).empty());
}

// 「最近会话」查询的测试夹具:临时根目录下每个子目录当一个项目目录用。
class RecentSessions : public testing::Test {
protected:
    void SetUp() override {
        root_ = std::filesystem::temp_directory_path() /
                ("ace-recent-" + std::to_string(std::random_device{}()));
        std::filesystem::create_directories(root_);
    }
    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(root_, ec);
    }
    std::string dir(const std::string& name) {
        std::filesystem::create_directories(root_ / name);
        return path_to_utf8(root_ / name);
    }
    // 在目录里落一份 meta;updated_at 为空时只写 created_at。
    void put(const std::string& directory, const std::string& id, const std::string& updated_at,
             bool no_workspace = false, const std::string& title = {}) {
        SessionMeta meta;
        meta.id = id;
        meta.title = title.empty() ? id : title;
        meta.created_at = "2020-11-05T00:00:00Z";
        meta.updated_at = updated_at;
        meta.no_workspace = no_workspace;
        ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(directory, id), meta));
    }
    static std::vector<std::string> ids(const std::vector<RecentSession>& sessions) {
        std::vector<std::string> out;
        for (const auto& session : sessions) out.push_back(session.meta.id);
        return out;
    }
    std::filesystem::path root_;
};

// 场景:反馈弹窗要「最近的几条会话」,来源是两个工作区的项目目录加两个无工作区
// 会话目录,里面混着已归档的、子代理的子会话、没有 updated_at 的,以及无工作区目录
// 里一条不属于它的记录。
// 期望:只收顶层、未归档的会话;按 updated_at 倒序(缺省用 created_at);无工作区
// 会话的工作区哈希为空串,其余带所在工作区的哈希;截到 limit。
TEST_F(RecentSessions, PicksNewestTopLevelUnarchivedSessionsAcrossDirectories) {
    const auto a = dir("ws-a"), b = dir("ws-b"), task1 = dir("task-1"), task2 = dir("task-2");
    put(a, "s1", "2020-11-01T00:00:00Z");
    put(b, "s2", "2020-11-03T00:00:00Z");
    put(b, "s-created-only", "");                  // 排序取 created_at = 2020-11-05
    put(task1, "t1", "2020-11-04T00:00:00Z", true);
    put(task2, "t2", "2020-11-02T00:00:00Z", true);
    put(task1, "stray", "2020-11-10T00:00:00Z");   // 无工作区目录里的普通记录,不算
    {
        SessionMeta archived;
        archived.id = "archived";
        archived.updated_at = "2020-11-09T00:00:00Z";
        archived.archived = true;
        ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(a, archived.id), archived));
        SessionMeta child;
        child.id = "child";
        child.updated_at = "2020-11-08T00:00:00Z";
        child.parent_session_id = "s1";
        ASSERT_TRUE(SessionStorage::write_meta(SessionStorage::meta_path(a, child.id), child));
    }
    const std::vector<SessionDirectoryScope> scopes = {
        {a, "aaaa", false}, {b, "bbbb", false}, {task1, "", true}, {task2, "", true}};
    SidebarMetadataCache cache;

    const auto all = cache.recent(scopes, 10);
    EXPECT_EQ(ids(all), (std::vector<std::string>{"s-created-only", "t1", "s2", "t2", "s1"}));
    ASSERT_EQ(all.size(), 5u);
    EXPECT_EQ(all[0].workspace_hash, "bbbb");
    EXPECT_EQ(all[1].workspace_hash, "");
    EXPECT_TRUE(all[1].meta.no_workspace);
    EXPECT_EQ(all[4].workspace_hash, "aaaa");

    EXPECT_EQ(ids(cache.recent(scopes, 3)),
              (std::vector<std::string>{"s-created-only", "t1", "s2"}));
    EXPECT_TRUE(cache.recent(scopes, 0).empty());
}

// 场景:活跃会话已经由调用方单独列出,磁盘上的同一条要跳过;另外同一个目录被
// 列了两次(两个工作区解析到同一个项目目录)。
// 期望:accept 拒掉的记录不占 limit 名额(后面的会话补上来);重复目录只看第一次,
// 结果里没有重复会话。
TEST_F(RecentSessions, RejectedRecordsFreeTheirSlotAndRepeatedDirectoriesAreReadOnce) {
    const auto a = dir("ws-a");
    put(a, "s1", "2020-11-01T00:00:00Z");
    put(a, "s2", "2020-11-02T00:00:00Z");
    put(a, "s3", "2020-11-03T00:00:00Z");
    const std::vector<SessionDirectoryScope> scopes = {{a, "aaaa", false}, {a, "aaaa", false}};
    SidebarMetadataCache cache;

    const auto picked = cache.recent(scopes, 2, [](const SessionMeta& meta, const std::string& hash) {
        EXPECT_EQ(hash, "aaaa");
        return meta.id != "s3";
    });
    EXPECT_EQ(ids(picked), (std::vector<std::string>{"s2", "s1"}));
    EXPECT_EQ(ids(cache.recent(scopes, 10)), (std::vector<std::string>{"s3", "s2", "s1"}));
}

// 场景:3 个工作区各 2 个会话,加 5 个无工作区会话(每个会话一个目录),连续两次
// 打开反馈弹窗;之后其中一个会话被改名。
// 期望:第一次每个 meta 文件只打开一次(11 个);第二次一个文件都不打开;改名后只
// 重读那一个,结果是新标题;侧栏随后用同一份缓存也不再读盘。
// 回归:旧实现每次打开弹窗都把所有工作区的全部会话文件重读一遍,无工作区会话还
// 按工作区个数重复读 —— 20 个工作区 + 372 个无工作区会话时,为了下拉框里的 20 条
// 要打开 12648 个文件、等 7.2 秒。
TEST_F(RecentSessions, ReadsEachMetaOnceThenServesFromTheSharedCache) {
    std::vector<SessionDirectoryScope> scopes;
    std::vector<std::string> directories;
    for (int index = 0; index < 3; ++index) {
        const auto workspace = dir("ws-" + std::to_string(index));
        put(workspace, "w" + std::to_string(index) + "a", "2020-11-01T00:00:0" + std::to_string(index) + "Z");
        put(workspace, "w" + std::to_string(index) + "b", "2020-11-02T00:00:0" + std::to_string(index) + "Z");
        scopes.push_back({workspace, "hash" + std::to_string(index), false});
        directories.push_back(workspace);
    }
    for (int index = 0; index < 5; ++index) {
        const auto task = dir("task-" + std::to_string(index));
        put(task, "t" + std::to_string(index), "2020-11-03T00:00:0" + std::to_string(index) + "Z", true);
        scopes.push_back({task, "", true});
        directories.push_back(task);
    }
    SidebarMetadataCache cache;
    const auto opened_by = [&](const std::function<void()>& action) {
        const auto before = session_read_metrics().files;
        action();
        return session_read_metrics().files - before;
    };

    std::vector<RecentSession> first, second, third;
    EXPECT_EQ(opened_by([&] { first = cache.recent(scopes, 4); }), 11u);
    EXPECT_EQ(ids(first), (std::vector<std::string>{"t4", "t3", "t2", "t1"}));
    EXPECT_EQ(opened_by([&] { second = cache.recent(scopes, 4); }), 0u);
    EXPECT_EQ(ids(second), ids(first));

    put(scopes[7].project_dir, "t4", "2020-11-04T00:00:00Z", true, "renamed with a longer title");
    EXPECT_EQ(opened_by([&] { third = cache.recent(scopes, 4); }), 1u);
    ASSERT_FALSE(third.empty());
    EXPECT_EQ(third.front().meta.id, "t4");
    EXPECT_EQ(third.front().meta.title, "renamed with a longer title");

    std::vector<SessionMeta> sidebar;
    EXPECT_EQ(opened_by([&] { sidebar = cache.read(directories); }), 0u);
    EXPECT_EQ(sidebar.size(), 11u);
}

// 场景:daemon 刚启动、缓存是空的,一个工作区里有 30 个很久没动过的旧会话(meta 的
// 修改时间是十年前)和 3 个最近几小时更新的会话;先打开反馈弹窗取最近 3 条,然后
// 侧栏加载这个工作区,再取最近 5 条。
// 期望:第一次只打开那 3 个新文件 —— meta 的修改时间不会早于里面记的 updated_at,
// 修改时间比当前第 3 名还旧的文件不可能排进来,不用读;没读的 30 个留给侧栏读;
// 之后取 5 条不再读盘,结果是 3 条新的加上旧会话里最新的两条。
// 回归:改成走缓存的第一版在冷启动时把所有 meta 全部解析一遍,真实数据上第一次
// 打开弹窗要读 5423 个文件。
TEST_F(RecentSessions, ColdListingOpensOnlyFilesRecentEnoughToRank) {
    using namespace std::chrono;
    const auto workspace = dir("ws");
    const auto ten_years_ago = std::filesystem::file_time_type::clock::now() - hours(24 * 365 * 10);
    for (int index = 0; index < 30; ++index) {
        const std::string id = "old" + std::string(index < 10 ? "0" : "") + std::to_string(index);
        put(workspace, id, "2000-01-01T00:00:" + std::string(index < 10 ? "0" : "") +
                               std::to_string(index) + "Z");
        std::filesystem::last_write_time(
            path_from_utf8(SessionStorage::meta_path(workspace, id)), ten_years_ago);
    }
    // 新会话的 updated_at 取真实的「几小时前」,这样不依赖测试机的日期。
    const auto hours_ago = [](int count) {
        const std::time_t at = system_clock::to_time_t(system_clock::now() - hours(count));
        std::tm tm_buf{};
#ifdef _WIN32
        gmtime_s(&tm_buf, &at);
#else
        gmtime_r(&at, &tm_buf);
#endif
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                      tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                      tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
        return std::string(buffer);
    };
    put(workspace, "new1", hours_ago(3));
    put(workspace, "new2", hours_ago(2));
    put(workspace, "new3", hours_ago(1));
    const std::vector<SessionDirectoryScope> scopes = {{workspace, "aaaa", false}};
    SidebarMetadataCache cache;
    const auto opened_by = [](const std::function<void()>& action) {
        const auto before = session_read_metrics().files;
        action();
        return session_read_metrics().files - before;
    };

    std::vector<RecentSession> top3, top5;
    EXPECT_EQ(opened_by([&] { top3 = cache.recent(scopes, 3); }), 3u);
    EXPECT_EQ(ids(top3), (std::vector<std::string>{"new3", "new2", "new1"}));

    std::vector<SessionMeta> sidebar;
    EXPECT_EQ(opened_by([&] { sidebar = cache.read({workspace}); }), 30u);
    EXPECT_EQ(sidebar.size(), 33u);

    EXPECT_EQ(opened_by([&] { top5 = cache.recent(scopes, 5); }), 0u);
    EXPECT_EQ(ids(top5), (std::vector<std::string>{"new3", "new2", "new1", "old29", "old28"}));
}

// 落盘索引的测试夹具:一个项目目录 + 一个索引目录,meta 的修改时间统一拨到一分钟前
// (刚写的文件落在「新鲜窗口」里,按设计不进索引)。
class SidebarMetaIndex : public RecentSessions {
protected:
    void put_settled(const std::string& directory, const std::string& id, const std::string& title) {
        put(directory, id, "2020-11-01T00:00:00Z", false, title);
        settle(directory, id);
    }
    static void settle(const std::string& directory, const std::string& id) {
        std::filesystem::last_write_time(
            path_from_utf8(SessionStorage::meta_path(directory, id)),
            std::filesystem::file_time_type::clock::now() - std::chrono::minutes(1));
    }
    static std::uint64_t opened_by(const std::function<void()>& action) {
        const auto before = session_read_metrics().files;
        action();
        return session_read_metrics().files - before;
    }
    static std::string id_of(int index) {
        return "s" + std::string(index < 10 ? "0" : "") + std::to_string(index);
    }
    // 每个 SidebarMetadataCache 对象相当于一次 daemon 进程:内存里的缓存不共享,
    // 能共享的只有 index_dir 里落盘的那份。
    static std::vector<SessionMeta> read_as_new_process(const std::string& index_dir,
                                                        const std::string& directory) {
        SidebarMetadataCache cache;
        cache.set_index_dir(index_dir);
        return cache.read({directory});
    }
};

// 场景:一个项目里有 40 个会话。daemon 第一次启动后侧栏读了这个项目;之后 daemon
// 重启(新的缓存对象,内存里什么都没有),侧栏再读同一个项目;接着其中一个会话被
// 改名、另一个被删除,daemon 又重启一次。
// 期望:第一次打开全部 40 个 meta 文件;重启后一个 meta 文件都不打开,结果和第一次
// 一样;改名、删除之后的那次重启只重读改过的那一个文件,删掉的会话不再出现。
// 回归:用户反馈「第一次打开时左边的项目长时间显示加载中」—— 每次进程启动都要把
// 每个可见项目的全部 meta 逐个打开,冷读每个文件 4 到 6 毫秒(实测 5065 个会话的
// 项目 24 秒),期间这个项目一直显示加载中。
TEST_F(SidebarMetaIndex, RestartReadsOnlyMetaFilesThatChanged) {
    const auto project = dir("project");
    const auto index_dir = path_to_utf8(root_ / "index");
    for (int index = 0; index < 40; ++index) put_settled(project, id_of(index), "title " + id_of(index));

    std::vector<SessionMeta> first, second, third;
    EXPECT_EQ(opened_by([&] { first = read_as_new_process(index_dir, project); }), 40u);
    ASSERT_EQ(first.size(), 40u);

    EXPECT_EQ(opened_by([&] { second = read_as_new_process(index_dir, project); }), 0u);
    ASSERT_EQ(second.size(), 40u);
    for (std::size_t index = 0; index < second.size(); ++index) {
        EXPECT_EQ(second[index].id, first[index].id);
        EXPECT_EQ(second[index].title, first[index].title);
        EXPECT_EQ(second[index].updated_at, first[index].updated_at);
    }

    put_settled(project, id_of(7), "renamed with a longer title");
    std::filesystem::remove(path_from_utf8(SessionStorage::meta_path(project, id_of(9))));
    EXPECT_EQ(opened_by([&] { third = read_as_new_process(index_dir, project); }), 1u);
    ASSERT_EQ(third.size(), 39u);
    const auto renamed = std::find_if(third.begin(), third.end(),
                                      [](const SessionMeta& meta) { return meta.id == id_of(7); });
    ASSERT_NE(renamed, third.end());
    EXPECT_EQ(renamed->title, "renamed with a longer title");
    EXPECT_TRUE(std::none_of(third.begin(), third.end(),
                             [](const SessionMeta& meta) { return meta.id == id_of(9); }));
}

// 场景:索引文件坏了(半截 JSON),或者是别的目录留下的(同名目录、不同路径),
// 或者是将来版本写的(版本号不认识)。
// 期望:三种情况都当索引不存在,老老实实读 meta 文件,结果正确;随后重写出一份
// 可用的索引(再启动一次不再读 meta)。
// 索引只是缓存,认不出来就不用,绝不能因为它读出错的会话列表。
TEST_F(SidebarMetaIndex, UnusableIndexIsIgnoredAndRebuilt) {
    const auto project = dir("project");
    const auto index_dir = path_to_utf8(root_ / "index");
    for (int index = 0; index < 40; ++index) put_settled(project, id_of(index), "title " + id_of(index));
    ASSERT_EQ(read_as_new_process(index_dir, project).size(), 40u);
    const auto index_file = root_ / "index" / "project.json";
    ASSERT_TRUE(std::filesystem::exists(index_file));
    std::string good;
    {
        std::ifstream input(index_file, std::ios::binary);
        good.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }
    const auto overwrite = [&](const std::string& content) {
        std::ofstream output(index_file, std::ios::binary | std::ios::trunc);
        output << content;
    };
    auto other_directory = json::parse(good);
    other_directory["directory"] = path_to_utf8(root_ / "elsewhere" / "project");
    auto future_version = json::parse(good);
    future_version["version"] = 999;

    for (const auto& broken : {good.substr(0, good.size() / 2), other_directory.dump(),
                               future_version.dump()}) {
        overwrite(broken);
        std::vector<SessionMeta> rows;
        EXPECT_EQ(opened_by([&] { rows = read_as_new_process(index_dir, project); }), 40u);
        EXPECT_EQ(rows.size(), 40u);
        EXPECT_EQ(opened_by([&] { rows = read_as_new_process(index_dir, project); }), 0u);
        EXPECT_EQ(rows.size(), 40u);
    }
}

// 场景:meta 文件里有一个当前版本不认识的字段(更新的版本写的)。当前版本读了
// 这个项目并落了索引;之后用户升级回那个更新的版本,它来读同一份索引。
// 期望:索引里的条目保留那个字段 —— 索引存的是 meta 文件的原文,不是当前版本
// 解码后再编码的结果。否则新版本从索引里读到的会话会一直缺字段,直到那个 meta
// 被重写(文件没变,修改时间和大小都对得上,不会重读)。
TEST_F(SidebarMetaIndex, IndexKeepsFieldsThisVersionDoesNotKnow) {
    const auto project = dir("project");
    const auto index_dir = path_to_utf8(root_ / "index");
    for (int index = 0; index < 40; ++index) put_settled(project, id_of(index), "title " + id_of(index));
    {
        const auto path = path_from_utf8(SessionStorage::meta_path(project, id_of(3)));
        json document;
        {
            std::ifstream input(path, std::ios::binary);
            document = json::parse(input);
        }
        document["written_by_a_newer_version"] = {{"answer", 42}};
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << document.dump(2);
    }
    settle(project, id_of(3));
    ASSERT_EQ(read_as_new_process(index_dir, project).size(), 40u);

    std::ifstream input(root_ / "index" / "project.json", std::ios::binary);
    const auto index = json::parse(input);
    const auto& stored = index.at("files").at(id_of(3) + ".meta.json").at("meta");
    EXPECT_EQ(stored.at("written_by_a_newer_version").at("answer"), 42);
    EXPECT_EQ(stored.at("title"), "title " + id_of(3));
}

// 场景:项目里只有 5 个会话;以及一个刚刚(不到两秒前)写过 meta 的大项目。
// 期望:小项目不落盘索引(直接读就是几次 IO,不值得多一个文件);大项目的索引里
// 不记刚写过的那个文件 —— 文件系统时间戳有粒度,同一个 tick 内再写一次、大小又
// 没变时,靠(修改时间, 大小)认不出来,这种文件留给下次启动重读。
TEST_F(SidebarMetaIndex, SmallDirectoriesAndJustWrittenFilesStayOutOfTheIndex) {
    const auto small = dir("small");
    const auto large = dir("large");
    const auto index_dir = path_to_utf8(root_ / "index");
    for (int index = 0; index < 5; ++index) put_settled(small, id_of(index), "t");
    for (int index = 0; index < 40; ++index) put_settled(large, id_of(index), "t");
    put(large, "fresh", "2020-11-02T00:00:00Z", false, "just written"); // 不拨回修改时间

    ASSERT_EQ(read_as_new_process(index_dir, small).size(), 5u);
    EXPECT_FALSE(std::filesystem::exists(root_ / "index" / "small.json"));

    ASSERT_EQ(read_as_new_process(index_dir, large).size(), 41u);
    std::vector<SessionMeta> rows;
    EXPECT_EQ(opened_by([&] { rows = read_as_new_process(index_dir, large); }), 1u);
    EXPECT_EQ(rows.size(), 41u);
}

// 场景:两个线程同时要同一个项目(侧栏列表和状态快照在冷启动时就是这样),
// 另有一个线程在读别的项目。
// 期望:同一个项目的 meta 一共只打开一遍(后到的线程等先到的读完,直接用结果),
// 三个线程都拿到完整的会话列表。
// 回归:原先侧栏列表、状态快照各走各的路,同一批文件冷读两遍;缓存外面还套着一把
// 全局锁,一个项目读得慢,所有项目的列表都跟着等。
TEST_F(SidebarMetaIndex, ConcurrentReadersOfOneDirectoryOpenItsFilesOnce) {
    const auto shared = dir("shared");
    const auto other = dir("other");
    for (int index = 0; index < 60; ++index) put_settled(shared, id_of(index), "t");
    for (int index = 0; index < 10; ++index) put_settled(other, id_of(index), "t");
    SidebarMetadataCache cache;
    std::atomic<std::uint64_t> opened{0};
    std::atomic<std::size_t> shared_rows{0}, other_rows{0};
    // 线程体显式列出捕获:都是本测试栈上的对象,线程在下面的花括号结束前汇合。
    const auto reader = [&cache, &opened](const std::string& directory, std::atomic<std::size_t>& rows) {
        const auto before = session_read_metrics().files; // 计数器是线程局部的
        rows += cache.read({directory}).size();
        opened += session_read_metrics().files - before;
    };
    {
        std::vector<JoiningThread> threads;
        threads.emplace_back([&reader, &shared, &shared_rows] { reader(shared, shared_rows); });
        threads.emplace_back([&reader, &shared, &shared_rows] { reader(shared, shared_rows); });
        threads.emplace_back([&reader, &other, &other_rows] { reader(other, other_rows); });
    }
    EXPECT_EQ(opened.load(), 70u);
    EXPECT_EQ(shared_rows.load(), 120u);
    EXPECT_EQ(other_rows.load(), 10u);
}

// 无工作区会话的夹具:每个会话一个项目目录(「一个目录一个会话,目录有几百上千个」)。
// 会话 id 和目录名用同一个编号,updated_at 随编号递增(编号越大越新)。
class ScatteredSessions : public SidebarMetaIndex {
protected:
    static std::string number(int index) {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "%04d", index);
        return buffer;
    }
    static std::string task_id(int index) { return "t" + number(index); }
    static std::string stamp_of(int index) {
        // 每个编号隔一分钟,保证 updated_at 互不相同、顺序与编号一致。
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "2020-11-%02dT%02d:%02d:00Z",
                      1 + index / 1440, (index / 60) % 24, index % 60);
        return buffer;
    }
    // 不经过 SessionStorage::write_meta 直接写文件:模拟「别的进程改了这个会话」。
    // 本进程经 write_meta 的改动会登记到 session_directory_changes,那是另一条路。
    static void write_as_other_process(const std::string& directory, const std::string& id,
                                       const std::string& title, const std::string& updated_at) {
        SessionMeta meta;
        meta.id = id;
        meta.title = title;
        meta.created_at = "2020-10-01T00:00:00Z";
        meta.updated_at = updated_at;
        meta.no_workspace = true;
        std::ofstream out(path_from_utf8(SessionStorage::meta_path(directory, id)),
                          std::ios::binary | std::ios::trunc);
        out << SessionStorage::meta_to_json(meta).dump(2) << '\n';
        out.close();
        settle(directory, id);
    }
    std::vector<std::string> make_tasks(int count) {
        // 目录名带上本用例的随机标记:「本进程改过哪些目录」是按目录名记的进程级
        // 记录(真实目录名是工作目录的 hash,不会重复),不同用例不能共用目录名。
        const std::string tag = std::to_string(std::random_device{}());
        std::vector<std::string> directories;
        for (int index = 0; index < count; ++index) {
            directories.push_back(dir("task-" + tag + "-" + number(index)));
            write_as_other_process(directories.back(), task_id(index), "title " + number(index),
                                   stamp_of(index));
        }
        return directories;
    }
    static std::string title_of(const std::vector<SessionMeta>& rows, const std::string& id) {
        const auto found = std::find_if(rows.begin(), rows.end(),
                                        [&id](const SessionMeta& meta) { return meta.id == id; });
        return found == rows.end() ? std::string{"<missing>"} : found->title;
    }
};

// 场景:20 个无工作区会话(目录不多),另一个进程改了其中最旧的一个的标题。
// 期望:每次调用都把 20 个目录全部核对,改动下一次调用就能看到 —— 会话少的用户
// 行为和原来的 read() 完全一样,分批核对只在目录多起来之后才生效。
TEST_F(ScatteredSessions, SmallSetIsFullyCheckedOnEveryCall) {
    const auto directories = make_tasks(20);
    SidebarMetadataCache cache;
    ASSERT_EQ(cache.read_scattered(directories).size(), 20u);
    EXPECT_EQ(cache.last_scattered_checks(), 20u);

    write_as_other_process(directories[0], task_id(0), "renamed elsewhere, longer", stamp_of(0));
    const auto rows = cache.read_scattered(directories);
    EXPECT_EQ(cache.last_scattered_checks(), 20u);
    EXPECT_EQ(title_of(rows, task_id(0)), "renamed elsewhere, longer");
}

// 场景:400 个无工作区会话,侧栏连续刷新;期间本进程给一个很旧的会话改了名
// (SessionStorage::write_meta),又永久删除了另一个旧会话(purge_session_files)。
// 期望:第一次每个目录都读(400 个 meta 各打开一次);之后每次只核对一小部分目录
// (最近更新的 32 个 + 轮到的 64 个),一个 meta 都不重读;本进程自己的改名和删除
// 不用等轮到,下一次刷新就反映出来。
// 回归:用户反馈无工作区会话两三千个时整个界面卡 —— 侧栏每 5 秒把每个会话的目录
// 各枚举一遍(3000 个会话实测每次 0.7 秒,慢机器上更久),改名 / 归档这类自己的操作
// 如果要等轮到才显示,又会出现「刚归档的会话过一会儿冒回来」。
TEST_F(ScatteredSessions, LargeSetChecksASliceButShowsOwnChangesAtOnce) {
    const auto directories = make_tasks(400);
    SidebarMetadataCache cache;

    std::vector<SessionMeta> rows;
    EXPECT_EQ(opened_by([&] { rows = cache.read_scattered(directories); }), 400u);
    EXPECT_EQ(rows.size(), 400u);
    EXPECT_EQ(cache.last_scattered_checks(), 400u);

    EXPECT_EQ(opened_by([&] { rows = cache.read_scattered(directories); }), 0u);
    EXPECT_EQ(rows.size(), 400u);
    EXPECT_EQ(cache.last_scattered_checks(), 96u); // 32 个最近的 + 64 个轮到的

    // 编号 200 既不在最近 32 个里,也还没轮到(刚核对过的是 0..63)。
    put(directories[200], task_id(200), stamp_of(200), true, "renamed here");
    std::string error;
    ASSERT_TRUE(SessionStorage::purge_session_files(directories[201], task_id(201), &error)) << error;
    EXPECT_EQ(opened_by([&] { rows = cache.read_scattered(directories); }), 1u);
    EXPECT_EQ(cache.last_scattered_checks(), 98u); // 多出来的两个是刚改过的目录
    EXPECT_EQ(rows.size(), 399u);
    EXPECT_EQ(title_of(rows, task_id(200)), "renamed here");
    EXPECT_EQ(title_of(rows, task_id(201)), "<missing>");
}

// 场景:400 个无工作区会话,另一个进程(桌面版每个工作区一个 daemon)改了两个会话:
// 一个是最近更新的,一个很旧。
// 期望:最近更新的那个下一次刷新就是新内容(最近的 32 个每次都核对);旧的那个
// 最多一轮之内看到(其余目录 64 个一批轮着核对,368 个目录 6 次轮完);
// everything = true 时不等轮转,当场全部核对。
TEST_F(ScatteredSessions, ChangesFromAnotherProcessShowWithinOneRound) {
    const auto directories = make_tasks(400);
    SidebarMetadataCache cache;
    ASSERT_EQ(cache.read_scattered(directories).size(), 400u);

    write_as_other_process(directories[399], task_id(399), "newest renamed elsewhere", stamp_of(399));
    write_as_other_process(directories[300], task_id(300), "old one renamed elsewhere", stamp_of(300));
    auto rows = cache.read_scattered(directories);
    EXPECT_EQ(title_of(rows, task_id(399)), "newest renamed elsewhere");

    int calls = 1;
    while (title_of(rows, task_id(300)) != "old one renamed elsewhere" && calls < 20) {
        rows = cache.read_scattered(directories);
        ++calls;
    }
    EXPECT_EQ(title_of(rows, task_id(300)), "old one renamed elsewhere");
    EXPECT_LE(calls, 7);

    write_as_other_process(directories[100], task_id(100), "found by a full check", stamp_of(100));
    rows = cache.read_scattered(directories, /*everything=*/true);
    EXPECT_EQ(cache.last_scattered_checks(), 400u);
    EXPECT_EQ(title_of(rows, task_id(100)), "found by a full check");
}

// 场景:列表里多了一个新会话的目录(新建任务),又少了一个目录(会话连同工作目录
// 被删掉);另有一个会话的项目目录整个不在了,但清单里还列着它。
// 期望:新目录当场读进来,不用等轮到;不在清单里的目录的会话立刻消失;项目目录
// 不在了的会话在轮到核对时消失,不会一直留在缓存里。
TEST_F(ScatteredSessions, DirectoriesAddedAndRemovedAreFollowedAtOnce) {
    auto directories = make_tasks(200);
    SidebarMetadataCache cache;
    ASSERT_EQ(cache.read_scattered(directories).size(), 200u);

    directories.push_back(dir("task-new"));
    write_as_other_process(directories.back(), "brand-new", "new task", "2020-12-01T00:00:00Z");
    auto rows = cache.read_scattered(directories);
    EXPECT_EQ(rows.size(), 201u);
    EXPECT_EQ(title_of(rows, "brand-new"), "new task");

    directories.erase(directories.begin() + 10);
    rows = cache.read_scattered(directories);
    EXPECT_EQ(rows.size(), 200u);
    EXPECT_EQ(title_of(rows, task_id(10)), "<missing>");

    std::filesystem::remove_all(path_from_utf8(directories[50]));
    rows = cache.read_scattered(directories, /*everything=*/true);
    EXPECT_EQ(rows.size(), 199u);
}

// 场景:400 个无工作区会话。daemon 第一次启动读完之后退出;停着的时候另一个进程
// 改了最新的那个会话和一个很旧的会话;然后 daemon 重启(新的缓存对象,只共享落盘
// 的索引目录)。
// 期望:重启后的第一次读取一个旧 meta 都不打开就给出全部 400 个会话(用落盘的那
// 一份),只核对一小部分目录;最新的那个会话当场就是改过的内容(最近更新的先核对,
// 用户眼前那几行总是准的);旧的那个在一轮之内纠正过来。
// 回归:无工作区会话的目录每个只有一个 meta,达不到单目录落盘索引的门槛,所以每次
// 启动都要把几千个 meta 逐个打开(3000 个会话实测 15 秒),期间「任务」一直显示加载中。
TEST_F(ScatteredSessions, RestartServesFromTheSavedIndexAndChecksRecentFirst) {
    const auto directories = make_tasks(400);
    const auto index_dir = path_to_utf8(root_ / "index");
    {
        SidebarMetadataCache first;
        first.set_index_dir(index_dir);
        EXPECT_EQ(opened_by([&] { EXPECT_EQ(first.read_scattered(directories).size(), 400u); }), 400u);
    }
    ASSERT_TRUE(std::filesystem::exists(root_ / "index" / "scattered-sessions.json"));

    write_as_other_process(directories[399], task_id(399), "newest changed while stopped", stamp_of(399));
    write_as_other_process(directories[5], task_id(5), "old one changed while stopped", stamp_of(5));

    SidebarMetadataCache restarted;
    restarted.set_index_dir(index_dir);
    std::vector<SessionMeta> rows;
    // 只重读核对时发现变了的文件:最新的那个必在其中,旧的那个轮到才读。
    EXPECT_LE(opened_by([&] { rows = restarted.read_scattered(directories); }), 2u);
    EXPECT_EQ(rows.size(), 400u);
    EXPECT_EQ(restarted.last_scattered_checks(), 96u);
    EXPECT_EQ(title_of(rows, task_id(399)), "newest changed while stopped");
    EXPECT_EQ(title_of(rows, task_id(123)), "title 0123");

    int calls = 1;
    while (title_of(rows, task_id(5)) != "old one changed while stopped" && calls < 20) {
        rows = restarted.read_scattered(directories);
        ++calls;
    }
    EXPECT_EQ(title_of(rows, task_id(5)), "old one changed while stopped");
    EXPECT_LE(calls, 7);
}

// 场景:落盘的那份索引是别的数据目录留下的(上级目录不同),或者文件坏了。
// 期望:当它不存在,逐个目录读 meta,结果正确 —— 索引只是缓存,认不出来就不用。
TEST_F(ScatteredSessions, IndexFromAnotherLocationOrCorruptIsIgnored) {
    const auto directories = make_tasks(120);
    const auto index_dir = path_to_utf8(root_ / "index");
    std::filesystem::create_directories(root_ / "index");
    const auto index_file = root_ / "index" / "scattered-sessions.json";
    {
        json wrong = {{"version", 1}, {"parent", "Z:/somewhere/else"},
                      {"directories", {{"task-0000", {{task_id(0) + ".meta.json",
                          {{"modified", 1}, {"size", 1}, {"meta", {{"id", task_id(0)}, {"title", "stale"}}}}}}}}}};
        std::ofstream(index_file, std::ios::binary) << wrong.dump();
    }
    {
        SidebarMetadataCache cache;
        cache.set_index_dir(index_dir);
        std::vector<SessionMeta> rows;
        EXPECT_EQ(opened_by([&] { rows = cache.read_scattered(directories); }), 120u);
        EXPECT_EQ(title_of(rows, task_id(0)), "title 0000");
    }
    std::ofstream(index_file, std::ios::binary | std::ios::trunc) << "{\"version\":1,\"direct";
    SidebarMetadataCache cache;
    cache.set_index_dir(index_dir);
    std::vector<SessionMeta> rows;
    EXPECT_EQ(opened_by([&] { rows = cache.read_scattered(directories); }), 120u);
    EXPECT_EQ(rows.size(), 120u);
}

// 场景:反馈弹窗的「最近会话」(recent)和侧栏(read_scattered)共用一份缓存。
// 一个旧会话被别的进程改了之后,先打开反馈弹窗:它只补读排得进前几名的文件,
// 这个旧会话变过的 meta 被它从缓存里拿掉、却没有读回来。
// 期望:随后侧栏刷新时这个会话仍然在,而且是新内容 —— 缓存不完整的目录下一次
// 必须核对,不能等轮到。
// 回归(改成分批核对时引入的风险):不处理的话,这个会话会从「任务」列表里消失
// 一两分钟,直到轮到它的目录。
TEST_F(ScatteredSessions, DirectoryLeftIncompleteByRecentIsReadAgain) {
    const auto directories = make_tasks(400);
    SidebarMetadataCache cache;
    ASSERT_EQ(cache.read_scattered(directories).size(), 400u);

    // 把文件的修改时间拨到三十年前:recent 认为「修改时间比当前第 3 名的 updated_at
    // 还旧的文件排不进来」,所以不会去读它。
    write_as_other_process(directories[200], task_id(200), "changed, but too old to rank", stamp_of(200));
    std::filesystem::last_write_time(
        path_from_utf8(SessionStorage::meta_path(directories[200], task_id(200))),
        std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * 365 * 30));
    std::vector<SessionDirectoryScope> scopes;
    for (const auto& directory : directories) scopes.push_back({directory, "", true});
    ASSERT_EQ(cache.recent(scopes, 3).size(), 3u);

    const auto rows = cache.read_scattered(directories);
    EXPECT_EQ(rows.size(), 400u);
    EXPECT_EQ(title_of(rows, task_id(200)), "changed, but too old to rank");
}
} // namespace

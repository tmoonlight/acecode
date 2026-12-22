// 把空闲会话移出内存再恢复(SessionRegistry::release_idle_session / acquire_or_restore)。
//
// 定时任务每跑一次开一个会话,每个会话占一个线程和几百 KB;以前跑完也一直留在内存里,任务一多
// daemon 就攒下几百个线程。覆盖:没人用才放、放完能原样恢复(含定时任务的写入范围)、放和恢复
// 同时发生时谁也拿不到已经关停的会话、别的 daemon 改过的记录不会被旧状态盖回去。

#include <gtest/gtest.h>

#include "agent/agent_loop.hpp"
#include "environment/data_dir_migration.hpp"
#include "permissions/permissions.hpp"
#include "session/session_manager.hpp"
#include "session/session_storage.hpp"
#include "session/session_writer_lease.hpp"
#include "session/thread_goal_store.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "tool/tool_executor.hpp"
#include "utils/utf8_path.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

using acecode::SessionEntry;
using acecode::SessionOptions;
using acecode::SessionRegistry;
using acecode::SessionStorage;
using IdleRelease = acecode::SessionRegistry::IdleRelease;

// 默认马上回一句话;hold 打开时卡住,模拟回合一直没结束。
class ReplyProvider : public acecode::LlmProvider {
public:
    acecode::ChatResponse chat(const std::vector<acecode::ChatMessage>&,
                               const std::vector<acecode::ToolDef>&) override {
        return {};
    }
    void chat_stream(const std::vector<acecode::ChatMessage>&, const std::vector<acecode::ToolDef>&,
                     const acecode::StreamCallback& callback, std::atomic<bool>* abort_flag) override {
        while (hold.load() && !(abort_flag && abort_flag->load())) std::this_thread::sleep_for(2ms);
        acecode::StreamEvent text;
        text.type = acecode::StreamEventType::Delta;
        text.content = "done";
        callback(text);
        acecode::StreamEvent done;
        done.type = acecode::StreamEventType::Done;
        callback(done);
    }
    std::string name() const override { return "reply-stub"; }
    bool is_authenticated() override { return true; }
    std::string model() const override { return "reply-stub"; }
    void set_model(const std::string&) override {}

    std::atomic<bool> hold{false};
};

bool wait_until(const std::function<bool()>& ready, std::chrono::milliseconds timeout = 15s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!ready() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(2ms);
    return ready();
}

class SessionReleaseTest : public testing::Test {
protected:
    void SetUp() override {
        cwd = fs::weakly_canonical(fs::temp_directory_path()) /
              ("acecode_release_" + std::to_string(std::random_device{}()));
        fs::create_directories(cwd);
        project_dir = SessionStorage::get_project_dir(acecode::path_to_utf8(cwd));
        acecode::SessionRegistryDeps deps;
        deps.provider_accessor = [p = provider] { return std::shared_ptr<acecode::LlmProvider>(p); };
        deps.tools = &tools;
        deps.cwd = acecode::path_to_utf8(cwd);
        deps.no_workspace_cache_root = acecode::path_to_utf8(cwd / "no-workspace");
        deps.template_permissions = &permissions;
        deps.auto_title_generator = [](const std::string&) { return std::optional<std::string>{}; };
        registry = std::make_unique<SessionRegistry>(std::move(deps));
        client = std::make_unique<acecode::LocalSessionClient>(*registry);
    }

    void TearDown() override {
        provider->hold.store(false);
        client.reset();
        registry->shutdown_all();
        registry.reset();
        std::error_code ec;
        fs::remove_all(acecode::path_from_utf8(project_dir), ec);
        fs::remove_all(cwd, ec);
    }

    SessionOptions loop_options() const {
        SessionOptions options;
        options.cwd = acecode::path_to_utf8(cwd);
        options.permission_mode = "yolo";
        options.loop_execution = true;
        options.loop_id = "loop-1";
        options.loop_run_id = "run-1";
        options.loop_system_context = "LOOP boundary for run-1";
        return options;
    }

    // 建一个会话并跑完一个回合。
    std::string finished_session(const SessionOptions& options) {
        const auto id = registry->create(options);
        EXPECT_TRUE(client->send_input(id, "work"));
        EXPECT_TRUE(wait_until([&] {
            const auto entry = registry->acquire(id);
            return !entry->loop->has_background_activity() && entry->sm->load_active_messages().size() >= 2;
        }));
        return id;
    }

    // 调度线程的用法:第一次只记下事件序号,之后没有动静才放。
    IdleRelease release(const std::string& id) {
        std::uint64_t seq = 0;
        IdleRelease result = IdleRelease::InUse;
        for (int i = 0; i < 3 && result == IdleRelease::InUse; ++i) {
            result = registry->release_idle_session(id, seq);
        }
        return result;
    }

    std::string meta_path(const std::string& id) const { return SessionStorage::meta_path(project_dir, id); }

    fs::path cwd;
    std::string project_dir;
    acecode::ToolExecutor tools;
    acecode::PermissionManager permissions;
    std::shared_ptr<ReplyProvider> provider = std::make_shared<ReplyProvider>();
    std::unique_ptr<SessionRegistry> registry;
    std::unique_ptr<acecode::LocalSessionClient> client;
};

} // namespace

// 场景:定时任务(完全访问权限)跑完,会话空闲;调度线程来放它,之后用户又点开它。
// 期望:放完登记表里没有它、写入租约也交还了,更新时间不变(侧栏按它排序);再恢复时记录都在,
// 而且仍是「定时任务的会话」——写入范围还限制在工作区里。
// 回归表现:只按记录恢复会丢掉执行身份,完全访问权限的会话就能写到工作区之外。
TEST_F(SessionReleaseTest, FinishedTaskSessionIsReleasedAndComesBackWithItsWriteBoundary) {
    const auto id = finished_session(loop_options());
    const auto before = SessionStorage::read_meta(meta_path(id));
    const auto boundary = registry->acquire(id)->loop->write_root();
    ASSERT_FALSE(boundary.empty());

    std::uint64_t seq = 0;
    EXPECT_EQ(registry->release_idle_session(id, seq), IdleRelease::InUse) << "第一次只记下序号";
    EXPECT_GT(seq, 0u);
    EXPECT_EQ(registry->release_idle_session(id, seq), IdleRelease::Released);
    EXPECT_EQ(registry->size(), 0u);
    EXPECT_FALSE(acecode::SessionWriterLease::read(project_dir, id).has_value());
    EXPECT_EQ(SessionStorage::read_meta(meta_path(id)).updated_at, before.updated_at);
    EXPECT_EQ(registry->release_idle_session(id, seq), IdleRelease::NotLoaded);

    // 页面照常走恢复接口,不带任何定时任务的信息。
    SessionOptions options;
    options.cwd = acecode::path_to_utf8(cwd);
    ASSERT_TRUE(registry->resume(id, options));
    const auto entry = registry->acquire(id);
    EXPECT_TRUE(entry->loop_execution);
    EXPECT_EQ(entry->loop_id, "loop-1");
    EXPECT_EQ(entry->loop_run_id, "run-1");
    EXPECT_EQ(entry->loop->write_root(), boundary);
    EXPECT_EQ(entry->loop->loop_execution_policy().system_context, "LOOP boundary for run-1");
    EXPECT_GE(entry->sm->load_active_messages().size(), 2u);
}

// 场景:页面手里的列表还没刷新,以为会话在内存里,直接来订阅或发消息。
// 期望:会话先自动恢复,订阅成功、消息能发出去;从没见过的会话仍然报不存在。
// 回归表现:订阅返回 unknown session,点开刚跑完的任务是一片空白。
TEST_F(SessionReleaseTest, SubscribingOrSendingToAReleasedSessionRestoresIt) {
    const auto id = finished_session(loop_options());
    ASSERT_EQ(release(id), IdleRelease::Released);
    const auto subscription = client->subscribe(id, [](const acecode::SessionEvent&) {});
    EXPECT_NE(subscription, 0u);
    EXPECT_TRUE(registry->acquire(id)->loop_execution);
    client->unsubscribe(id, subscription);

    ASSERT_EQ(release(id), IdleRelease::Released);
    EXPECT_TRUE(client->send_input(id, "one more thing"));
    EXPECT_EQ(client->subscribe("20260101-000000-none", [](const acecode::SessionEvent&) {}), 0u);

    // 没有工作区的任务同样能恢复到原来的目录。
    auto options = loop_options();
    options.cwd.clear();
    options.no_workspace = true;
    const auto loose = finished_session(options);
    const auto loose_cwd = registry->acquire(loose)->cwd;
    ASSERT_EQ(release(loose), IdleRelease::Released);
    const auto restored = registry->acquire_or_restore(loose);
    ASSERT_NE(restored, nullptr);
    EXPECT_TRUE(restored->no_workspace);
    EXPECT_EQ(restored->cwd, loose_cwd);
}

// 场景:会话空着,但有页面在订阅 / 有请求正拿着它 / 有进行中的目标 / 数据目录正在迁移 / 回合还没结束。
// 期望:都不放;占用消失后才放。活动目标不放,是因为恢复会话会让目标接着跑,等于自己开了新回合。
TEST_F(SessionReleaseTest, SessionsSomeoneIsUsingStayInMemory) {
    const auto id = finished_session(loop_options());
    const auto subscription = client->subscribe(id, [](const acecode::SessionEvent&) {});
    EXPECT_EQ(release(id), IdleRelease::InUse) << "有页面在看";
    client->unsubscribe(id, subscription);

    {
        const auto held = registry->acquire(id);
        EXPECT_EQ(release(id), IdleRelease::InUse) << "有请求正拿着它";
        EXPECT_TRUE(held->loop->submit("still alive")) << "没放成的会话要照常可用";
        ASSERT_TRUE(wait_until([&] { return !held->loop->has_background_activity(); }));

        auto* goals = held->sm->goal_store();
        ASSERT_NE(goals, nullptr);
        ASSERT_TRUE(goals->replace_thread_goal(id, "finish", std::nullopt, acecode::ThreadGoalStatus::Active));
    }
    EXPECT_EQ(release(id), IdleRelease::InUse) << "有进行中的目标";
    ASSERT_TRUE(registry->acquire(id)->sm->goal_store()->pause_active_thread_goal(id));

    {
        std::unique_lock<std::shared_mutex> migrating(acecode::environment::data_dir_write_mutex());
        IdleRelease during = IdleRelease::Released;
        std::thread([&] { during = release(id); }).join();
        EXPECT_EQ(during, IdleRelease::InUse) << "数据目录迁移正在复制文件";
    }

    provider->hold.store(true);
    ASSERT_TRUE(client->send_input(id, "long work"));
    EXPECT_EQ(release(id), IdleRelease::InUse) << "回合还在跑";
    provider->hold.store(false);
    ASSERT_TRUE(wait_until([&] { return !registry->acquire(id)->loop->has_background_activity(); }));
    EXPECT_EQ(release(id), IdleRelease::Released);
}

// 场景:这次运行派过子代理;子代理空闲着留在内存里,后台给它挂着一个只推状态的常驻订阅。
// 期望:子代理还在跑时整组都不放;都空闲后主会话和子代理一起放,那个常驻订阅不算「有人在看」。
TEST_F(SessionReleaseTest, SubagentsAreReleasedTogetherWithTheirMainSession) {
    const auto id = finished_session(loop_options());
    auto child_options = loop_options();
    child_options.parent_session_id = id;
    child_options.subagent_depth = 1;
    const auto child = finished_session(child_options);
    registry->acquire(child)->status_listeners.store(1);
    client->subscribe(child, [](const acecode::SessionEvent&) {});

    provider->hold.store(true);
    ASSERT_TRUE(client->send_input(child, "more"));
    EXPECT_EQ(release(id), IdleRelease::InUse);
    EXPECT_EQ(registry->size(), 2u);
    provider->hold.store(false);
    ASSERT_TRUE(wait_until([&] { return !registry->acquire(child)->loop->has_background_activity(); }));

    EXPECT_EQ(release(id), IdleRelease::Released);
    EXPECT_EQ(registry->size(), 0u);
    const auto restored = registry->acquire_or_restore(child);
    ASSERT_NE(restored, nullptr);
    EXPECT_EQ(restored->parent_session_id, id);
    EXPECT_TRUE(restored->loop_execution) << "子代理也要带回写入范围";
}

// 场景:会话在本进程内存里时,服务另一个工作区的 daemon 把它归档了 / 删掉了,随后本进程来放它。
// 期望:归档标记还在、删掉的 meta 不会被重新写出来。
// 回归表现:收尾时照例写一遍手里的旧 meta,归档的会话过几分钟又回到侧栏。
TEST_F(SessionReleaseTest, ReleaseDoesNotOverwriteAnArchiveOrDeleteFromAnotherDaemon) {
    const auto archived = finished_session(loop_options());
    auto meta = SessionStorage::read_meta(meta_path(archived));
    meta.archived = true;
    ASSERT_TRUE(SessionStorage::write_meta(meta_path(archived), meta));
    ASSERT_EQ(release(archived), IdleRelease::Released);
    EXPECT_TRUE(SessionStorage::read_meta(meta_path(archived)).archived);

    const auto deleted = finished_session(loop_options());
    ASSERT_TRUE(fs::remove(acecode::path_from_utf8(meta_path(deleted))));
    ASSERT_EQ(release(deleted), IdleRelease::Released);
    EXPECT_FALSE(fs::exists(acecode::path_from_utf8(meta_path(deleted))));
}

// 场景:后台不停地放同一个会话,同时几个请求不停地来拿它、发消息。
// 期望:凡是拿到手的会话都还活着(能收下消息),一条消息都不丢;全程没有死锁。
// 回归表现:放和恢复交错时,请求拿到的是已经关停的会话,消息发不出去。
TEST_F(SessionReleaseTest, ReleaseRacingWithRequestsNeverHandsOutAClosedSession) {
    const auto id = finished_session(loop_options());
    std::atomic<bool> stop{false};
    std::atomic<int> released{0};
    std::atomic<int> rejected{0};
    std::thread releaser([&] {
        while (!stop.load()) {
            if (release(id) == IdleRelease::Released) ++released;
        }
    });
    std::vector<std::thread> requests;
    std::atomic<int> sent{0};
    for (int worker = 0; worker < 3; ++worker) {
        requests.emplace_back([&] {
            for (int i = 0; i < 12; ++i) {
                if (client->send_input(id, "ping")) ++sent;
                else ++rejected;
                std::this_thread::sleep_for(3ms);
            }
        });
    }
    for (auto& request : requests) request.join();
    ASSERT_TRUE(wait_until([&] { return released.load() > 0; }));
    stop.store(true);
    releaser.join();

    EXPECT_EQ(rejected.load(), 0);
    const auto entry = registry->acquire_or_restore(id);
    ASSERT_NE(entry, nullptr);
    ASSERT_TRUE(wait_until([&] { return !entry->loop->has_background_activity(); }));
    int pings = 0;
    for (const auto& message : entry->sm->load_active_messages()) {
        if (message.role == "user" && message.content.find("ping") != std::string::npos) ++pings;
    }
    EXPECT_EQ(pings, sent.load());
}

// 场景:后台不停地放同一个会话,四个请求同时不停地来取它(不发消息,放和恢复的次数比上一条多得多)。
// 期望:会话一直存在,每次都取得到。
// 回归表现:先查「在不在内存里」、再查「是不是刚放掉的」,两步之间会话正好被别的请求恢复好,两边都查
// 不到就当成会话不存在;刚恢复好又立刻被放掉时同样取空。表现为偶尔一条消息发不出去,CI 上时过时不过。
TEST_F(SessionReleaseTest, RequestsAlwaysFindASessionThatIsBeingReleasedAndRestored) {
    // 每放一次都有一个空窗,放够这么多次才压得到;机器很忙时按时间收尾,不强求次数。
    constexpr int kReleases = 60;
    const auto id = finished_session(loop_options());
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    std::atomic<int> released{0};
    std::atomic<int> missing{0};
    std::atomic<bool> stop{false};
    std::vector<std::thread> requests;
    for (int worker = 0; worker < 4; ++worker) {
        requests.emplace_back([&] {
            while (!stop.load()) {
                if (!registry->acquire_or_restore(id)) ++missing;
                std::this_thread::yield();
            }
        });
    }
    while (released.load() < kReleases && std::chrono::steady_clock::now() < deadline) {
        if (release(id) == IdleRelease::Released) ++released;
    }
    stop.store(true);
    for (auto& request : requests) request.join();

    EXPECT_GT(released.load(), 0);
    EXPECT_EQ(missing.load(), 0) << "放了 " << released.load() << " 次";
}

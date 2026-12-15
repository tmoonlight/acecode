// 官方插件「新插件」提醒的单元测试:合并规则(基线、新名字、下架 / 已装、换工坊)、
// 看过之后的清除、记录文件读写,以及后台检测的时间安排(启动即查、3~4 小时随机、失败 30 分钟
// 重试、多个 daemon 错开)。网络全部用注入的假传输,时间和随机数也由测试给定,数据目录在临时目录里。

#include "plugin_install/official_plugin_news.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/state_file.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>

#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace acecode::plugins;
using acecode_test::PluginTempDir;
using nlohmann::json;

namespace {

// 更新源 http://127.0.0.1:8080/ → 工坊地址是端口加 10000。
constexpr const char* kUpdateBase = "http://127.0.0.1:8080/";
constexpr const char* kWorkshop = "http://127.0.0.1:18080/";
constexpr long long kHour = 60LL * 60 * 1000;
constexpr long long kMinute = 60LL * 1000;

OfficialCatalog catalog_of(std::vector<std::pair<std::string, bool>> entries, const std::string& workshop = kWorkshop) {
    OfficialCatalog catalog;
    catalog.ok = true;
    catalog.workshop = workshop;
    for (const auto& [name, installed] : entries) {
        catalog.plugins.push_back({{"name", name}, {"installed", installed}});
    }
    return catalog;
}

std::vector<std::string> names(const json& state, const char* key) {
    std::vector<std::string> out;
    if (state.contains(key)) {
        for (const auto& item : state[key]) out.push_back(item.get<std::string>());
    }
    return out;
}

json workshop_record(char key, const std::string& name) {
    return {{"key", std::string(64, key)}, {"name", name}, {"version", "1.0.0"}, {"bytes", 100}};
}

// 假工坊:返回当前目录,记下被请求了几次;status 改成非 200 模拟连不上。
struct FakeWorkshop {
    json catalog = {{"plugins", json::array()}};
    long status = 200;
    int fetches = 0;

    OfficialPluginTransport transport() {
        OfficialPluginTransport t;
        t.fetch = [this](const std::string& url) {
            ++fetches;
            acecode::upgrade::HttpTextResult result;
            result.status_code = status;
            if (url == std::string(kWorkshop) + "api/plugins") result.body = catalog.dump();
            return result;
        };
        t.download = [](const std::string&, const std::filesystem::path&) {
            acecode::upgrade::DownloadResult result;
            result.status_code = 404;
            return result;
        };
        return t;
    }
};

// 后台检测的测试台:假工坊 + 可拨的时钟 + 固定随机数 + 记下每次推送。
struct WatchBench {
    PluginTempDir dir;
    FakeWorkshop workshop;
    long long now = 1'800'000'000'000LL;
    std::uint64_t random = 0; // 0 → 间隔正好 3 小时
    std::vector<std::vector<std::string>> published;
    std::unique_ptr<CatalogNewsWatcher> watcher;

    explicit WatchBench(const std::string& tag) : dir(tag) {
        CatalogNewsWatchHooks hooks;
        hooks.update_base = [] { return std::string(kUpdateBase); };
        hooks.publish = [this](const std::vector<std::string>& unseen) { published.push_back(unseen); };
        hooks.now_ms = [this] { return now; };
        hooks.random = [this] { return random; };
        watcher = std::make_unique<CatalogNewsWatcher>(
            dir.data_dir(), std::make_shared<OfficialPluginCatalog>(workshop.transport()), std::move(hooks));
    }

    json state() const { return acecode::read_state_json_at(catalog_news_path(dir.data_dir())); }
    void set_checked_at(long long value) {
        std::filesystem::create_directories(acecode::path_from_utf8(plugins_home_dir(dir.data_dir())));
        acecode::update_state_json_at(catalog_news_path(dir.data_dir()), [value](json& s) {
            s["checked_at_ms"] = value;
            return true;
        });
    }
};

} // namespace

// 场景:随机源给出 0、最大值和各种大数。
// 期望:下一次检测的间隔都落在 [3 小时, 4 小时] 里(用户要求「每隔 3~4 小时内随机」)。
TEST(OfficialPluginNews, IntervalStaysBetweenThreeAndFourHours) {
    EXPECT_EQ(catalog_news_interval(0), std::chrono::hours(3));
    const std::uint64_t span = 60ULL * 60 * 1000;
    EXPECT_EQ(catalog_news_interval(span), std::chrono::hours(4));
    EXPECT_EQ(catalog_news_interval(span + 1), std::chrono::hours(3));
    for (std::uint64_t value : {1ULL, 12345ULL, 0xFFFFFFFFFFFFFFFFULL, 0x8000000000000000ULL}) {
        const auto interval = catalog_news_interval(value);
        EXPECT_GE(interval, std::chrono::hours(3)) << value;
        EXPECT_LE(interval, std::chrono::hours(4)) << value;
    }
}

// 场景:第一次拿到非空目录(刚升级到有这个功能的版本,工坊里已有几个插件)。
// 期望:全部记为见过、一个红点都不亮;记下工坊地址和检测时间。
TEST(OfficialPluginNews, FirstCatalogBecomesTheQuietBaseline) {
    json state = json::object();
    EXPECT_TRUE(merge_catalog_news(state, catalog_of({{"fireworks", false}, {"typesafe", true}}), 100));
    EXPECT_EQ(names(state, "known"), (std::vector<std::string>{"fireworks", "typesafe"}));
    EXPECT_TRUE(catalog_news_unseen(state).empty());
    EXPECT_EQ(state["workshop"], kWorkshop);
    EXPECT_EQ(catalog_news_checked_at(state), 100);
}

// 场景:建过基线后工坊上架了两个新插件,其中一个用户已经自己装上了(上传 / 预装)。
// 期望:没装的那个记为新插件;装了的只记为见过,不亮点。
TEST(OfficialPluginNews, NewListingsThatAreNotInstalledBecomeUnseen) {
    json state = json::object();
    merge_catalog_news(state, catalog_of({{"fireworks", false}}), 100);
    EXPECT_TRUE(merge_catalog_news(state, catalog_of({{"fireworks", false}, {"weather", false}, {"mine", true}}), 200));
    EXPECT_EQ(catalog_news_unseen(state), (std::vector<std::string>{"weather"}));
    EXPECT_EQ(names(state, "known"), (std::vector<std::string>{"fireworks", "weather", "mine"}));
}

// 场景:拉目录失败(ok=false),或工坊暂时返回空目录。
// 期望:见过的名单和新插件名单都不动;否则恢复后会把所有插件重新当成新的亮一遍。
// 空目录也不建基线:等第一次拿到插件时才建。
TEST(OfficialPluginNews, FailedOrEmptyCatalogLeavesStateAlone) {
    json state = json::object();
    OfficialCatalog failed;
    failed.ok = false;
    EXPECT_FALSE(merge_catalog_news(state, failed, 100));
    EXPECT_TRUE(state.empty());

    EXPECT_TRUE(merge_catalog_news(state, catalog_of({}), 100)); // 只记了检测时间
    EXPECT_FALSE(state.contains("known"));

    merge_catalog_news(state, catalog_of({{"fireworks", false}}), 200);
    merge_catalog_news(state, catalog_of({{"fireworks", false}, {"weather", false}}), 300);
    EXPECT_FALSE(merge_catalog_news(state, catalog_of({}), std::nullopt));
    EXPECT_EQ(catalog_news_unseen(state), (std::vector<std::string>{"weather"}));
    EXPECT_EQ(names(state, "known").size(), 2u);
}

// 场景:新插件还没被看过就下架了,另一个新插件被用户装上了。
// 期望:两个都不再算新插件;见过的名单保留它们(再上架也不会重新亮点)。
TEST(OfficialPluginNews, DelistedOrInstalledPluginsLeaveUnseen) {
    json state = json::object();
    merge_catalog_news(state, catalog_of({{"fireworks", false}}), 100);
    merge_catalog_news(state, catalog_of({{"fireworks", false}, {"a", false}, {"b", false}}), 200);
    ASSERT_EQ(catalog_news_unseen(state).size(), 2u);
    EXPECT_TRUE(merge_catalog_news(state, catalog_of({{"fireworks", false}, {"b", true}}), std::nullopt));
    EXPECT_TRUE(catalog_news_unseen(state).empty());
    EXPECT_EQ(names(state, "known"), (std::vector<std::string>{"fireworks", "a", "b"}));
    EXPECT_FALSE(merge_catalog_news(state, catalog_of({{"fireworks", false}, {"a", false}}), std::nullopt));
    EXPECT_TRUE(catalog_news_unseen(state).empty());
}

// 场景:用户把更新源换成了别的服务器(工坊地址跟着变),那边的插件和原来完全不同。
// 期望:按新工坊重新建基线,不把那边所有插件都当成新的;原来没看的红点也清掉。
TEST(OfficialPluginNews, SwitchingWorkshopRebuildsTheBaseline) {
    json state = json::object();
    merge_catalog_news(state, catalog_of({{"fireworks", false}}), 100);
    merge_catalog_news(state, catalog_of({{"fireworks", false}, {"weather", false}}), 200);
    ASSERT_EQ(catalog_news_unseen(state).size(), 1u);
    EXPECT_TRUE(merge_catalog_news(state, catalog_of({{"other", false}}, "https://intranet.example/workshop/"), 300));
    EXPECT_TRUE(catalog_news_unseen(state).empty());
    EXPECT_EQ(names(state, "known"), (std::vector<std::string>{"other"}));
    EXPECT_EQ(state["workshop"], "https://intranet.example/workshop/");
}

// 场景:用户打开插件页,页面把看到的新插件名报回来;其中混了一个早已不在名单里的名字。
// 期望:报回的名字从新插件名单里去掉,其余保留;全是陌生名字时不算改动(不写盘)。
TEST(OfficialPluginNews, AcknowledgeRemovesOnlyTheGivenNames) {
    json state = json::object();
    merge_catalog_news(state, catalog_of({{"base", false}}), 100);
    merge_catalog_news(state, catalog_of({{"base", false}, {"a", false}, {"b", false}}), 200);
    EXPECT_TRUE(acknowledge_catalog_news(state, {"a", "ghost"}));
    EXPECT_EQ(catalog_news_unseen(state), (std::vector<std::string>{"b"}));
    EXPECT_FALSE(acknowledge_catalog_news(state, {"ghost"}));
}

// 场景:记录文件里被手改出坏数据(非字符串、不合法的插件名、重复名字)。
// 期望:读出来的名单只有合法且不重复的插件名,不抛异常。
TEST(OfficialPluginNews, UnseenIgnoresMalformedEntries) {
    const json state = {{"unseen", json::array({"good", 3, "../evil", "good", "also-good"})}};
    EXPECT_EQ(catalog_news_unseen(state), (std::vector<std::string>{"good", "also-good"}));
    EXPECT_TRUE(catalog_news_unseen(json::array()).empty());
    EXPECT_EQ(catalog_news_checked_at(json{{"checked_at_ms", "x"}}), 0);
}

// 场景:接口那条路:记录一次目录、读新插件名单、用户看过后清掉。
// 期望:文件落在 <data_dir>/plugins/catalog-news.json,读写结果与纯函数一致。
TEST(OfficialPluginNews, FileRoundTrip) {
    PluginTempDir dir("plugin-news-file");
    EXPECT_TRUE(read_catalog_news(dir.data_dir()).empty());
    ASSERT_TRUE(record_catalog_news(dir.data_dir(), catalog_of({{"base", false}}), 100));
    ASSERT_TRUE(record_catalog_news(dir.data_dir(), catalog_of({{"base", false}, {"weather", false}}), std::nullopt));
    EXPECT_TRUE(std::filesystem::exists(acecode::path_from_utf8(catalog_news_path(dir.data_dir()))));
    EXPECT_EQ(read_catalog_news(dir.data_dir()), (std::vector<std::string>{"weather"}));
    const auto remaining = acknowledge_catalog_news_file(dir.data_dir(), {"weather"});
    ASSERT_TRUE(remaining.has_value());
    EXPECT_TRUE(remaining->empty());
    EXPECT_TRUE(read_catalog_news(dir.data_dir()).empty());
}

// 场景:daemon 启动(第一次 tick),之后时钟一点点往前走。
// 期望:启动立即联网检测一次;离下次检测还差 1 毫秒时不联网;到点(随机数 0 → 正好 3 小时)再检测一次。
TEST(OfficialPluginNews, WatcherChecksAtStartupThenAfterTheRandomInterval) {
    WatchBench bench("plugin-news-schedule");
    bench.workshop.catalog["plugins"] = json::array({workshop_record('a', "fireworks")});
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 1);
    EXPECT_EQ(catalog_news_checked_at(bench.state()), bench.now);

    bench.now += 3 * kHour - 1;
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 1);

    bench.workshop.catalog["plugins"].push_back(workshop_record('b', "weather"));
    bench.now += 1;
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 2);
    EXPECT_EQ(read_catalog_news(bench.dir.data_dir()), (std::vector<std::string>{"weather"}));
}

// 场景:启动时工坊连不上(开机网络还没好)。
// 期望:不等 3~4 小时,30 分钟后重试;失败不写检测时间、不建基线。
TEST(OfficialPluginNews, WatcherRetriesSoonerAfterAFailure) {
    WatchBench bench("plugin-news-retry");
    bench.workshop.status = 503;
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 1);
    EXPECT_EQ(catalog_news_checked_at(bench.state()), 0);

    bench.now += 30 * kMinute - 1;
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 1);
    bench.now += 1;
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 2);
}

// 场景:桌面版同时拉起几个工作区的 daemon,另一个 30 秒前刚检测过。
// 期望:这个 daemon 启动时不再联网,下一次排在 3~4 小时之后。
TEST(OfficialPluginNews, WatcherSkipsTheStartupCheckRightAfterAnotherDaemon) {
    WatchBench bench("plugin-news-startup-dedupe");
    bench.set_checked_at(bench.now - 30 * 1000);
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 0);
    bench.now += 3 * kHour;
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 1);
}

// 场景:这个 daemon 检测过后 1 小时,另一个 daemon 也检测了一次;3 小时后这个 daemon 到点。
// 期望:离另一个的检测还不到 3 小时,不联网,改成跟着它的时间排(它的检测时间 + 3 小时)。
TEST(OfficialPluginNews, WatcherFollowsAnotherDaemonsLaterCheck) {
    WatchBench bench("plugin-news-periodic-dedupe");
    const long long start = bench.now;
    bench.watcher->tick();
    ASSERT_EQ(bench.workshop.fetches, 1);
    bench.set_checked_at(start + kHour);

    bench.now = start + 3 * kHour;
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 1);
    bench.now = start + 4 * kHour - 1;
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 1);
    bench.now = start + 4 * kHour;
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 2);
}

// 场景:新插件名单从空变成有、再被用户看过变回空;中间有几次没有变化的检查。
// 期望:每次变化推一次(页面据此画 / 去掉红点),没变化不推;一开始就是空的不推。
TEST(OfficialPluginNews, WatcherPublishesOnlyChanges) {
    WatchBench bench("plugin-news-publish");
    bench.watcher->publish_if_changed();
    EXPECT_TRUE(bench.published.empty());

    ASSERT_TRUE(record_catalog_news(bench.dir.data_dir(), catalog_of({{"base", false}}), std::nullopt));
    ASSERT_TRUE(record_catalog_news(bench.dir.data_dir(), catalog_of({{"base", false}, {"weather", false}}), std::nullopt));
    bench.watcher->publish_if_changed();
    bench.watcher->publish_if_changed();
    ASSERT_EQ(bench.published.size(), 1u);
    EXPECT_EQ(bench.published[0], (std::vector<std::string>{"weather"}));

    ASSERT_TRUE(acknowledge_catalog_news_file(bench.dir.data_dir(), {"weather"}).has_value());
    bench.watcher->publish_if_changed();
    ASSERT_EQ(bench.published.size(), 2u);
    EXPECT_TRUE(bench.published[1].empty());
}

// 场景:daemon 退出时先停检测器,之后接口还在处理最后几个请求、调了推送。
// 期望:停了以后不再联网、不再推送。
TEST(OfficialPluginNews, StoppedWatcherNeitherFetchesNorPublishes) {
    WatchBench bench("plugin-news-stop");
    bench.watcher->stop();
    bench.watcher->tick();
    EXPECT_EQ(bench.workshop.fetches, 0);
    ASSERT_TRUE(record_catalog_news(bench.dir.data_dir(), catalog_of({{"base", false}}), std::nullopt));
    ASSERT_TRUE(record_catalog_news(bench.dir.data_dir(), catalog_of({{"base", false}, {"x", false}}), std::nullopt));
    bench.watcher->publish_if_changed();
    EXPECT_TRUE(bench.published.empty());
}

// 场景:真正起后台线程(tick 间隔调到 10 毫秒),工坊里有新插件。
// 期望:线程启动后很快完成第一次检测并推送;stop() 能及时返回。
TEST(OfficialPluginNews, BackgroundThreadRunsTheStartupCheck) {
    PluginTempDir dir("plugin-news-thread");
    ASSERT_TRUE(record_catalog_news(dir.data_dir(), catalog_of({{"base", false}}), std::nullopt));
    FakeWorkshop workshop;
    workshop.catalog["plugins"] = json::array({workshop_record('a', "base"), workshop_record('b', "weather")});
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::string> seen;
    CatalogNewsWatchHooks hooks;
    hooks.update_base = [] { return std::string(kUpdateBase); };
    hooks.publish = [&mu, &cv, &seen](const std::vector<std::string>& unseen) {
        std::lock_guard<std::mutex> lock(mu);
        seen = unseen;
        cv.notify_all();
    };
    hooks.tick = std::chrono::milliseconds(10);
    CatalogNewsWatcher watcher(dir.data_dir(), std::make_shared<OfficialPluginCatalog>(workshop.transport()),
                               std::move(hooks));
    watcher.start();
    {
        std::unique_lock<std::mutex> lock(mu);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(10), [&seen] { return !seen.empty(); }));
        EXPECT_EQ(seen, (std::vector<std::string>{"weather"}));
    }
    watcher.stop();
}

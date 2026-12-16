// 插件设置页按钮的 command 动作运行器、选项变更广播的比较逻辑(openspec add-plugin-settings-actions)。

#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_options.hpp"
#include "plugins/plugin_secret_store.hpp"
#include "plugins/plugin_store.hpp"
#include "test_support/plugins/plugin_fixture.hpp"
#include "utils/utf8_path.hpp"
#include "web/plugin_action_runner.hpp"
#include "web/plugin_options_watch.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

using namespace acecode::plugins;
using acecode::web::PluginActionHooks;
using acecode::web::PluginActionRunner;
using acecode::web::PluginOptionState;
using acecode::web::changed_plugin_options;
using acecode::web::parse_plugin_action_event;
using acecode_test::PluginTempDir;
using nlohmann::json;

namespace {

// 收集运行器推给页面的事件,等到某个 type 出现。
struct EventLog {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<json> events;
    int options_written = 0;

    PluginActionHooks hooks() {
        PluginActionHooks out;
        out.publish = [this](const json& payload) {
            std::lock_guard<std::mutex> lock(mu);
            events.push_back(payload);
            cv.notify_all();
        };
        out.options_written = [this](const std::string&) {
            std::lock_guard<std::mutex> lock(mu);
            ++options_written;
        };
        return out;
    }
    std::optional<json> wait_for(const std::string& type, std::chrono::seconds timeout = std::chrono::seconds(20)) {
        std::unique_lock<std::mutex> lock(mu);
        std::optional<json> found;
        cv.wait_for(lock, timeout, [this, &type, &found] {
            for (const auto& event : events) {
                if (event.value("type", std::string{}) == type) {
                    found = event;
                    return true;
                }
            }
            return false;
        });
        return found;
    }
    std::vector<json> of(const std::string& type) {
        std::lock_guard<std::mutex> lock(mu);
        std::vector<json> out;
        for (const auto& event : events) {
            if (event.value("type", std::string{}) == type) out.push_back(event);
        }
        return out;
    }
};

// 写一个带 command 动作的插件并登记;script_lines 是程序要输出的各行(Windows 用 .cmd,别处用 sh)。
LoadedPlugin install_action_plugin(const PluginTempDir& dir, const std::vector<std::string>& script_lines,
                                   bool resident) {
    std::string cmd = "@echo off\r\n";
    std::string sh = "#!/bin/sh\n";
    for (const auto& line : script_lines) {
        if (line == "SLEEP") {
            cmd += "ping -n 30 127.0.0.1 >nul\r\n";
            sh += "sleep 30\n";
        } else {
            cmd += "echo " + line + "\r\n";
            sh += "printf '%s\\n' '" + line + "'\n";
        }
    }
    dir.write("src/demo/bin/tool.cmd", cmd);
    const auto tool = dir.write("src/demo/bin/tool", sh);
    std::error_code ec;
    std::filesystem::permissions(tool, std::filesystem::perms::owner_all, std::filesystem::perm_options::add, ec);
    dir.write("src/demo/.acecode-plugin/plugin.json", json{
        {"name", "demo"},
        {"userConfig", {{"region", {{"type", "string"}, {"title", "Region"}, {"default", "cn"}}}}},
        {"settingsActions", json::array({
            {{"id", "run"}, {"title", "Run"}, {"kind", "command"}, {"command", "bin/tool"},
             {"commandWindows", "bin/tool.cmd"}, {"resident", resident}},
        })},
    }.dump());
    InstalledPlugin record;
    record.name = "demo";
    record.install_path = acecode::path_to_utf8(dir.root() / "src" / "demo");
    record.source_type = "local";
    EXPECT_TRUE(put_installed_plugin(dir.data_dir(), record));
    auto catalog = load_plugin_catalog(dir.data_dir());
    const auto* plugin = catalog.find("demo");
    EXPECT_NE(plugin, nullptr);
    return plugin ? *plugin : LoadedPlugin{};
}

} // namespace

// 场景:插件程序的标准输出:合法事件、不认识的事件、不是 JSON 的日志行、协议外的网址。
// 期望:只认 set_options / open_url / notify / result;网址只收 http(s);提示文字截到 500 字节以内。
TEST(PluginActionEvents, ParsesOnlyProtocolEvents) {
    EXPECT_TRUE(parse_plugin_action_event(R"({"event":"set_options","options":{"a":"b"}})"));
    EXPECT_TRUE(parse_plugin_action_event(R"({"event":"open_url","url":"https://x.example/a"})"));
    EXPECT_FALSE(parse_plugin_action_event(R"({"event":"open_url","url":"file:///c:/x"})"));
    EXPECT_FALSE(parse_plugin_action_event(R"({"event":"run_shell","cmd":"x"})"));
    EXPECT_FALSE(parse_plugin_action_event("starting server on 39011"));
    const auto notify = parse_plugin_action_event(json{{"event", "notify"}, {"text", std::string(900, 'n')},
                                                       {"level", "weird"}}.dump());
    ASSERT_TRUE(notify);
    EXPECT_EQ((*notify)["text"].get<std::string>().size(), 500u);
    EXPECT_EQ((*notify)["level"], "info");
    const auto result = parse_plugin_action_event(R"({"event":"result","ok":false,"message":"bad"})");
    ASSERT_TRUE(result);
    EXPECT_EQ((*result)["ok"], false);
}

// 场景:一次性 command 动作的程序依次输出提示、写选项、打开网址、一行日志、结果,然后退出。
// 期望:页面依次收到 started / notify / open_url / exit;exit 带结果的 ok、message 与 data;
// 程序交还的 region 写进安装记录(走统一写入口),并通知一次「选项写进去了」;日志行被忽略。
TEST(PluginActionRunner, OneShotProgramStreamsEventsAndWritesOptions) {
    ScopedPluginSecretBackend secrets;
    PluginTempDir dir("action-oneshot");
    const auto plugin = install_action_plugin(dir, {
        R"({"event":"notify","text":"hello","level":"ok"})",
        R"({"event":"set_options","options":{"region":"eu"}})",
        R"({"event":"open_url","url":"https://example.com/login"})",
        "plain log line",
        R"({"event":"result","ok":true,"message":"done","data":{"n":1}})",
    }, false);
    ASSERT_FALSE(plugin.name.empty());
    EventLog log;
    PluginActionRunner runner(dir.data_dir(), log.hooks());
    std::string error;
    ASSERT_TRUE(runner.start(plugin, plugin.manifest.settings_actions[0], "run-1", json::object(), &error)) << error;
    const auto exit = log.wait_for("exit");
    ASSERT_TRUE(exit);
    EXPECT_EQ((*exit)["ok"], true);
    EXPECT_EQ((*exit)["reason"], "result");
    EXPECT_EQ((*exit)["message"], "done");
    EXPECT_EQ((*exit)["data"]["n"], 1);
    EXPECT_EQ((*exit)["runId"], "run-1");
    ASSERT_EQ(log.of("notify").size(), 1u);
    EXPECT_EQ(log.of("notify")[0]["text"], "hello");
    ASSERT_EQ(log.of("open_url").size(), 1u);
    EXPECT_EQ(log.of("open_url")[0]["url"], "https://example.com/login");
    EXPECT_EQ(find_installed_plugin(dir.data_dir(), "demo")->options.value("region", std::string{}), "eu");
    EXPECT_EQ(log.options_written, 1);
    EXPECT_TRUE(runner.running("demo").empty());
}

// 场景:常驻动作(本机配置页服务)一直在运行,用户点「停止」;另一次在它运行时再点一次按钮。
// 期望:运行中 running() 列出它;再点一次先结束旧的再起新的(同一动作只留一个实例);
// 停止后收到 reason=stopped 的 exit,running() 不再列出。
TEST(PluginActionRunner, ResidentRunIsSingleInstanceAndStoppable) {
    PluginTempDir dir("action-resident");
    const auto plugin = install_action_plugin(dir, {R"({"event":"notify","text":"up"})", "SLEEP"}, true);
    ASSERT_FALSE(plugin.name.empty());
    EventLog log;
    PluginActionRunner runner(dir.data_dir(), log.hooks());
    std::string error;
    ASSERT_TRUE(runner.start(plugin, plugin.manifest.settings_actions[0], "first", json::object(), &error)) << error;
    ASSERT_TRUE(log.wait_for("notify"));
    EXPECT_EQ(runner.running("demo"), (std::vector<std::string>{"run"}));

    ASSERT_TRUE(runner.start(plugin, plugin.manifest.settings_actions[0], "second", json::object(), &error));
    const auto first_exit = log.wait_for("exit");
    ASSERT_TRUE(first_exit);
    EXPECT_EQ((*first_exit)["runId"], "first");
    EXPECT_EQ((*first_exit)["reason"], "stopped");

    EXPECT_TRUE(runner.stop("demo", "run"));
    const auto exits = log.of("exit");
    ASSERT_EQ(exits.size(), 2u);
    EXPECT_EQ(exits[1]["runId"], "second");
    EXPECT_EQ(exits[1]["ok"], false);
    EXPECT_TRUE(runner.running("demo").empty());
    EXPECT_FALSE(runner.stop("demo", "run"));
}

// 场景:常驻动作的程序(Windows 上经 .cmd 外壳)又拉起一个子进程,子进程过 2 秒写一个标记文件;
// 用户在 0.5 秒时点「停止」。
// 期望:子进程跟着结束,标记文件始终没有出现。
// 回归:以前只结束直接子进程(.cmd 外壳),真正的程序成了孤儿,常驻的本机服务一直占着端口,
// 「再点一次先结束旧的再起新的」就会因为端口被占而失败。
TEST(PluginActionRunner, StopEndsTheWholeProcessTree) {
    PluginTempDir dir("action-tree");
    const auto marker = dir.root() / "child-survived.txt";
    const std::string marker_path = acecode::path_to_utf8(marker);
    dir.write("src/demo/bin/tool.cmd", "@echo off\r\nstart /b cmd /c \"ping -n 3 127.0.0.1 >nul & echo x > \"" +
                                         marker_path + "\"\"\r\nping -n 30 127.0.0.1 >nul\r\n");
    const auto tool = dir.write("src/demo/bin/tool", "#!/bin/sh\n(sleep 2; touch '" + marker_path + "') &\nsleep 30\n");
    std::error_code ec;
    std::filesystem::permissions(tool, std::filesystem::perms::owner_all, std::filesystem::perm_options::add, ec);
    dir.write("src/demo/.acecode-plugin/plugin.json", json{
        {"name", "demo"},
        {"settingsActions", json::array({
            {{"id", "run"}, {"title", "Run"}, {"kind", "command"}, {"command", "bin/tool"},
             {"commandWindows", "bin/tool.cmd"}, {"resident", true}},
        })},
    }.dump());
    InstalledPlugin record;
    record.name = "demo";
    record.install_path = acecode::path_to_utf8(dir.root() / "src" / "demo");
    record.source_type = "local";
    ASSERT_TRUE(put_installed_plugin(dir.data_dir(), record));
    const auto catalog = load_plugin_catalog(dir.data_dir());
    const auto* plugin = catalog.find("demo");
    ASSERT_NE(plugin, nullptr);
    EventLog log;
    PluginActionRunner runner(dir.data_dir(), log.hooks());
    std::string error;
    ASSERT_TRUE(runner.start(*plugin, plugin->manifest.settings_actions[0], "tree", json::object(), &error)) << error;
    ASSERT_TRUE(log.wait_for("started"));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    EXPECT_TRUE(runner.stop("demo", "run"));
    std::this_thread::sleep_for(std::chrono::seconds(4));
    EXPECT_FALSE(std::filesystem::exists(marker));
}

// 场景:选项变更核对:revision 前进一步(用记录里的 options_changed)、有人手改文件(revision 没动)、
// 敏感键从无到有、新装的插件。
// 期望:前两种给出变了的键,敏感键只给名字;新装的插件不算选项变化;什么都没变不报。
TEST(PluginOptionsWatch, ReportsChangedKeysPerPlugin) {
    std::map<std::string, PluginOptionState> before;
    before["a"].revision = 3;
    before["a"].options = {{"region", "cn"}};
    before["b"].options = {{"mode", "x"}};
    auto after = before;
    after["a"].revision = 4;
    after["a"].last_changed = {"token"};
    after["a"].secret_keys = {"token"};
    after["b"].options = {{"mode", "y"}};
    after["c"].revision = 1;
    const auto changes = changed_plugin_options(before, after);
    ASSERT_EQ(changes.size(), 2u);
    EXPECT_EQ(changes.at("a"), (std::vector<std::string>{"token"}));
    EXPECT_EQ(changes.at("b"), (std::vector<std::string>{"mode"}));
    EXPECT_TRUE(changed_plugin_options(after, after).empty());
}

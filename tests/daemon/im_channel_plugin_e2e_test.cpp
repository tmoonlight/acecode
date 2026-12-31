#include <gtest/gtest.h>

#include "channels/core/group_chat_tool.hpp"
#include "channels/core/platforms.hpp"
#include "config/config.hpp"
#include "daemon/im_channels.hpp"
#include "daemon/rc_session_catalog.hpp"
#include "permissions/permissions.hpp"
#include "plugin_install/plugin_install.hpp"
#include "plugins/plugin_catalog.hpp"
#include "plugins/plugin_store.hpp"
#include "session_host/local_session_client.hpp"
#include "session_host/session_registry.hpp"
#include "test_support/agent/stub_provider.hpp"
#include "tool/tool_executor.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <random>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

// 外部平台插件端到端(openspec add-channel-platform-plugins):daemon 的生产装配
// (register_im_channel_plugins + make_im_channel_host)+ 真实 SessionRegistry / AgentLoop(脚本化模型)
// + 真实插件子进程(tests/channels/helpers/fake_channel_plugin)。覆盖:连接器目录里的清单被注册、
// 自己发给自己的消息往返、群消息到点汇总进代答会话、代答会话只能经 send_to_group_chat 发群
// (带前缀)、AI 的普通回复不进群、插件报告需要登录时卡片能触发登录。
// 还覆盖运行期对账(ImChannelPlatformSync):已安装插件自带的通道清单装上就出现、跟随插件选项与
// 启停,连接器目录里后放进来的清单不用重启也能被发现。

namespace acecode::daemon {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using std::chrono::milliseconds;

const char* home_key() {
#ifdef _WIN32
    return "USERPROFILE";
#else
    return "HOME";
#endif
}

void set_env(const char* key, const std::string& value) {
#ifdef _WIN32
    _putenv_s(key, value.c_str());
#else
    if (value.empty()) unsetenv(key);
    else setenv(key, value.c_str(), 1);
#endif
}

bool wait_until(const std::function<bool()>& ready, milliseconds timeout = std::chrono::seconds(15)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (ready()) return true;
        std::this_thread::sleep_for(milliseconds(20));
    }
    return ready();
}

class ImChannelPluginEndToEnd : public testing::Test {
protected:
    void SetUp() override {
        home = fs::temp_directory_path() / ("acecode_plugin_e2e_" + std::to_string(std::random_device{}()));
        fs::create_directories(home);
        if (const char* previous = std::getenv(home_key())) {
            previous_home = previous;
            had_home = true;
        }
        set_env(home_key(), path_to_utf8(home));
        previous_mode = override_run_mode_for_test(RunMode::User);
        reset_data_dir_cache_for_test();

        SessionRegistryDeps deps;
        deps.provider_accessor = [p = provider] { return std::shared_ptr<LlmProvider>(p); };
        deps.tools = &tools;
        deps.cwd = path_to_utf8(home);
        deps.template_permissions = &permissions;
        deps.no_workspace_cache_root = path_to_utf8(home / "no-workspace");
        deps.auto_title_generator = [](const std::string&) { return std::optional<std::string>{"title"}; };
        registry = std::make_unique<SessionRegistry>(std::move(deps));
        client = std::make_unique<LocalSessionClient>(*registry);
        tools.register_tool(channels::core::create_send_to_group_chat_tool(
            [this](const std::string& id, const std::string& text) { return host->send_to_group(id, text); }));
    }

    void TearDown() override {
        if (host) host->stop();
        host.reset();
        client.reset();
        if (registry) registry->shutdown_all();
        registry.reset();
        channels::core::register_plugin_platforms({});
        set_env(home_key(), had_home ? previous_home : std::string{});
        override_run_mode_for_test(previous_mode);
        reset_data_dir_cache_for_test();
        std::error_code ec;
        fs::remove_all(home, ec);
    }

    // 在 <data_dir>/connectors/example 放一份清单,指向假插件;只写文件,不注册。
    fs::path write_connector_manifest(std::vector<std::string> extra_args = {}) {
        const auto dir = im_channel_plugins_root() / "example";
        fs::create_directories(dir);
        log = dir / "frames.log";
        std::vector<std::string> args{"--log", "${manifest_dir}/frames.log", "--account", "me", "--name", "Zhang San"};
        for (auto& arg : extra_args) args.push_back(std::move(arg));
        const json manifest{{"schema", "acecode.channel-platform.v1"},
                            {"name", "example"},
                            {"label", "Example IM"},
                            {"command", ACECODE_FAKE_CHANNEL_PLUGIN_PATH},
                            {"args", args},
                            {"account", "self"},
                            {"features", {"watched_groups"}}};
        std::ofstream(dir / "channel-platform.json", std::ios::binary) << manifest.dump();
        return dir / "channel-platform.json";
    }
    // 连接器目录里放好清单并注册(daemon 启动时的做法)。
    void install_plugin(std::vector<std::string> extra_args = {}) {
        write_connector_manifest(std::move(extra_args));
        const auto names = register_im_channel_plugins(im_channel_plugins_root());
        ASSERT_EQ(names, std::vector<std::string>{"example"});
    }
    // 写一个 ACECode 插件的源目录:一个选项 token、一条 SessionStart 钩子、根目录一份通道清单
    // (平台名 example)。假插件把收到的帧和两个环境变量记进 home 下固定位置的日志
    // (安装目录每次安装都不同,日志不能放在清单目录里)。
    // display_options:清单把卡片名与说明交给插件选项 displayName / cardDescription(默认「示例频道」/ 空)。
    fs::path write_channel_plugin(bool display_options = false) {
        const auto src = home / "plugin-src";
        fs::create_directories(src / ".acecode-plugin");
        fs::create_directories(src / "hooks");
        log = home / "plugin-frames.log";
        json user_config{{"token", {{"type", "string"}, {"title", "Token"}, {"description", "d"}}}};
        if (display_options) {
            user_config["displayName"] = {{"type", "string"}, {"title", "Name"}, {"default", "示例频道"}};
            user_config["cardDescription"] = {{"type", "string"}, {"title", "Description"}};
        }
        std::ofstream(src / ".acecode-plugin" / "plugin.json", std::ios::binary)
            << json{{"name", "chat"}, {"version", "1.0.0"}, {"userConfig", user_config}}.dump();
        std::ofstream(src / "hooks" / "hooks.json", std::ios::binary)
            << R"({"hooks":{"SessionStart":[{"hooks":[{"type":"command","command":"python sync.py"}]}]}})";
        std::ofstream(src / "channel-platform.json", std::ios::binary)
            << json{{"schema", "acecode.channel-platform.v1"},
                    {"name", "example"},
                    {"label", "Example IM"},
                    {"command", ACECODE_FAKE_CHANNEL_PLUGIN_PATH},
                    {"args",
                     {"--log", path_to_utf8(log), "--account", "me", "--no-inbound", "--log-env",
                      "ACECODE_PLUGIN_OPTION_TOKEN", "--log-env", "ACECODE_PLUGIN_NAME"}},
                    {"account", "self"},
                    {"description", display_options ? "清单里的说明" : ""},
                    {"labelOption", display_options ? "displayName" : ""},
                    {"descriptionOption", display_options ? "cardDescription" : ""}}
                   .dump();
        return src;
    }
    void set_token(const std::string& value) {
        ASSERT_TRUE(plugins::set_plugin_options(get_acecode_dir(), "chat", json{{"token", value}}));
        plugins::invalidate_process_plugin_catalog();
    }
    void set_chat_enabled(bool enabled) {
        ASSERT_TRUE(plugins::set_plugin_enabled(get_acecode_dir(), "chat", enabled));
        plugins::invalidate_process_plugin_catalog();
    }
    bool connected() { return platform().value("state", "") == "connected"; }
    bool logged(const std::string& needle) { return frames().find(needle) != std::string::npos; }

    void start_host() {
        ImChannelDeps deps;
        deps.registry = registry.get();
        deps.client = client.get();
        deps.config = &config;
        deps.config_mu = &config_mu;
        const auto projects = path_to_utf8(path_from_utf8(get_acecode_dir()) / "projects");
        deps.catalog = [this, projects](const std::optional<std::string>& query) {
            return build_rc_session_catalog(projects, *client, query);
        };
        deps.broadcast = [](const std::string&, const json&) {};
        deps.root = home / "channels";
        deps.tune_services = [this](channels::core::HostServices& services) {
            services.standby_retry = milliseconds(50);
            services.conversation.clock = [this] {
                return std::chrono::steady_clock::now() + std::chrono::seconds(clock_offset_s.load());
            };
            services.tune_plugin = [](im::plugin::PluginTransportOptions& options) {
                options.initial_backoff = milliseconds(50);
            };
        };
        host = make_im_channel_host(std::move(deps));
        host->start();
    }

    json platform() {
        const auto snapshot = host->snapshot();
        for (const auto& item : snapshot["platforms"])
            if (item.value("platform", "") == "example") return item;
        return json::object();
    }
    std::vector<json> sends() {
        std::vector<json> out;
        std::ifstream in(log, std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            const auto frame = json::parse(line, nullptr, false);
            if (frame.is_object() && frame.value("method", "") == "send_text") out.push_back(frame["params"]);
        }
        return out;
    }
    bool sent(const std::string& kind, const std::string& chat, const std::string& text) {
        for (const auto& params : sends()) {
            const auto address = params.value("address", json::object());
            if (address.value("kind", "") == kind && address.value("chat", "") == chat &&
                params.value("text", "") == text)
                return true;
        }
        return false;
    }
    std::string frames() {
        std::ifstream in(log, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    bool model_saw(const std::string& needle) {
        for (int i = 0; i < provider->turn_count(); ++i)
            for (const auto& message : provider->messages_for_turn(i))
                if (message.role == "user" && message.content.find(needle) != std::string::npos) return true;
        return false;
    }

    fs::path home;
    fs::path log;
    ToolExecutor tools;
    PermissionManager permissions;
    AppConfig config;
    std::shared_mutex config_mu;
    std::shared_ptr<acecode_test::StubLlmProvider> provider = std::make_shared<acecode_test::StubLlmProvider>();
    std::unique_ptr<SessionRegistry> registry;
    std::unique_ptr<LocalSessionClient> client;
    std::unique_ptr<channels::core::ChannelHost> host;
    std::atomic<int> clock_offset_s{0};
    std::string previous_home;
    bool had_home = false;
    RunMode previous_mode = RunMode::User;
};

// 场景:连接器目录装好插件清单,在卡片里设置一个关注的群(前缀 [AI] )后连接;插件随即推来
// 一条自己发给自己的消息和一条群消息;时间推进过轮询间隔。
// 期望:自聊消息进会话、回复经插件发回自聊;群消息到点汇总进单独的代答会话,该会话的工具表
// 只有白名单工具、系统提示带 <group-delegate>;模型调用 send_to_group_chat 后插件收到带前缀的群消息,
// 模型的普通回复不进群。设置里的默认权限模式是「完全访问权限」:自聊会话跟随它,代答会话仍是 default
// (回归:以前消息通道新建的会话一律写死 default)。
TEST_F(ImChannelPluginEndToEnd, SelfChatAndGroupDelegateRoundTrip) {
    permissions.set_mode(PermissionMode::Yolo);
    install_plugin();
    start_host();
    ASSERT_TRUE(platform().value("plugin", false));
    ASSERT_EQ(platform().value("label", ""), "Example IM");
    auto& runtime = host->platform("example");
    runtime.set_settings({{"groups", "g1"}, {"poll_interval_s", 30}, {"prefix", "[AI] "}, {"prompt", "只回答排期问题"}});

    provider->push_text("你好,我在");                               // 自聊回复
    provider->push_tool_call("send_to_group_chat", R"({"text":"收到"})");  // 代答:发群
    provider->push_text("已经在群里回复了");                           // 代答会话的正文,不进群
    runtime.set_enabled(true);

    ASSERT_TRUE(wait_until([&] { return platform().value("state", "") == "connected"; })) << platform().dump() << frames();
    EXPECT_EQ(platform().value("display_name", ""), "Zhang San");
    // 用户在卡片上点了连接:插件收到的 initialize 带 reason=user。
    EXPECT_NE(frames().find(R"("reason":"user")"), std::string::npos) << frames();
    ASSERT_TRUE(wait_until([&] { return model_saw("hello"); }));
    ASSERT_TRUE(wait_until([&] { return sent("private", "me", "你好,我在"); }));

    clock_offset_s = 31;
    ASSERT_TRUE(wait_until([&] { return model_saw("[群聊新消息] 群「测试群」"); }));
    ASSERT_TRUE(wait_until([&] { return sent("group", "g1", "[AI] 收到"); }));
    ASSERT_TRUE(wait_until([&] { return provider->turn_count() >= 3; }));
    std::this_thread::sleep_for(milliseconds(200));
    for (const auto& params : sends()) EXPECT_EQ(params.value("text", "").find("已经在群里回复了"), std::string::npos);

    // 代答会话(第 2 次模型请求)的工具表与系统提示。
    bool delegate_turn_checked = false;
    for (int i = 0; i < provider->turn_count(); ++i) {
        const auto messages = provider->messages_for_turn(i);
        if (messages.empty() || messages[0].content.find("<group-delegate>") == std::string::npos) continue;
        std::vector<std::string> names;
        for (const auto& tool : provider->tools_for_turn(i)) names.push_back(tool.name);
        EXPECT_NE(std::find(names.begin(), names.end(), "send_to_group_chat"), names.end());
        EXPECT_NE(messages[0].content.find("只回答排期问题"), std::string::npos);
        delegate_turn_checked = true;
        break;
    }
    EXPECT_TRUE(delegate_turn_checked);
    // 自聊会话看不到发群工具。
    std::vector<std::string> first;
    for (const auto& tool : provider->tools_for_turn(0)) first.push_back(tool.name);
    EXPECT_EQ(std::find(first.begin(), first.end(), "send_to_group_chat"), first.end());

    bool delegate_binding = false;
    bool self_binding = false;
    const auto snapshot = platform();  // 先存下来:range-for 不延长临时对象子对象的生命周期
    for (const auto& binding : snapshot["bindings"]) {
        const auto mode = registry->permission_mode(binding.value("session_id", ""));
        ASSERT_TRUE(mode.has_value()) << binding.dump();
        if (binding.value("delegate", false) && binding.value("chat", "") == "g1") {
            delegate_binding = true;
            EXPECT_EQ(*mode, PermissionMode::Default);
        } else {
            self_binding = true;
            EXPECT_EQ(*mode, PermissionMode::Yolo);
        }
    }
    EXPECT_TRUE(delegate_binding);
    EXPECT_TRUE(self_binding);
}

// 场景:插件一启动就报告需要登录(账号在别处登录被踢下线后重启的情形),用户点了卡片上的「登录」。
// 期望:快照 login_required 为真、不算已连接;login 操作转给插件后变为已连接。
TEST_F(ImChannelPluginEndToEnd, LoginRequiredIsSurfacedAndLoginReconnects) {
    install_plugin({"--login-required", "--no-inbound"});
    start_host();
    host->platform("example").set_enabled(true);
    ASSERT_TRUE(wait_until([&] { return platform().value("login_required", false); }));
    EXPECT_EQ(platform().value("state", ""), "failed");
    host->platform("example").action("login", json::object());
    ASSERT_TRUE(wait_until([&] { return platform().value("state", "") == "connected"; })) << platform().dump() << frames();
    EXPECT_FALSE(platform().value("login_required", true));
}

// 场景:daemon 已经在运行、没有任何插件平台;用户装了一个带消息通道清单的插件,填了选项后点连接;
// 之后改选项、停用插件、重新启用,最后卸载。全程不重启宿主。
// 期望:装完对账一次卡片就出现,但没点连接之前不运行插件程序;连接后子进程环境里有插件名与
// 选项值(与插件钩子同一套变量);改选项后子进程按新值重启并自动连回;选项值不出现在通道快照里;
// 停用插件卡片消失,重新启用后之前开着的自动连上;卸载后卡片消失。
// 回归保护:以前通道只在 daemon 启动时从连接器目录扫一次,插件要靠钩子把自己拷过去再重启才出现。
TEST_F(ImChannelPluginEndToEnd, PluginBundledChannelFollowsInstallOptionsAndEnablement) {
    start_host();
    plugins::ScopedProcessPluginCatalog catalog({get_acecode_dir(), {}, std::nullopt});
    ImChannelPlatformSync sync(*host, im_channel_plugins_root(), std::chrono::hours(1));
    sync.sync_now();
    ASSERT_FALSE(host->has_platform("example"));

    const auto installed = plugins::install_plugin_from_directory(get_acecode_dir(), write_channel_plugin(), {});
    ASSERT_TRUE(installed.ok) << installed.error;
    ASSERT_EQ(installed.report["channels"].size(), 1u);
    sync.sync_now();
    ASSERT_TRUE(host->has_platform("example"));
    EXPECT_TRUE(platform().value("plugin", false));
    EXPECT_EQ(platform().value("label", ""), "Example IM");
    EXPECT_TRUE(frames().empty());

    set_token("v1");
    sync.sync_now();
    host->platform("example").set_enabled(true);
    ASSERT_TRUE(wait_until([&] { return connected(); })) << platform().dump() << frames();
    EXPECT_TRUE(logged(R"("ACECODE_PLUGIN_OPTION_TOKEN":"v1")")) << frames();
    EXPECT_TRUE(logged(R"("ACECODE_PLUGIN_NAME":"chat")")) << frames();

    set_token("v2-secret");
    sync.sync_now();
    ASSERT_TRUE(wait_until([&] { return logged(R"("ACECODE_PLUGIN_OPTION_TOKEN":"v2-secret")"); })) << frames();
    ASSERT_TRUE(wait_until([&] { return connected(); })) << platform().dump();
    EXPECT_EQ(host->snapshot().dump().find("v2-secret"), std::string::npos);

    // 连接器目录里出现同名清单(插件的钩子把自己拷了一份过去):插件那份继续生效,不重启、不报错。
    write_connector_manifest({"--no-inbound"});
    log = home / "plugin-frames.log";
    const auto collected = collect_im_channel_platforms(im_channel_plugins_root());
    ASSERT_EQ(collected.platforms.size(), 1u);
    EXPECT_FALSE(collected.platforms[0].plugin->env.empty());
    EXPECT_TRUE(collected.errors.empty());
    const auto before = frames();
    sync.sync_now();
    EXPECT_EQ(frames(), before);
    fs::remove_all(im_channel_plugins_root());

    set_chat_enabled(false);
    sync.sync_now();
    EXPECT_FALSE(host->has_platform("example"));
    EXPECT_TRUE(platform().empty());
    ASSERT_TRUE(wait_until([&] { return logged(R"("method":"shutdown")"); })) << frames();

    set_chat_enabled(true);
    sync.sync_now();
    ASSERT_TRUE(host->has_platform("example"));
    ASSERT_TRUE(wait_until([&] { return connected(); })) << platform().dump();

    ASSERT_TRUE(plugins::uninstall_plugin(get_acecode_dir(), "chat", false));
    sync.sync_now();
    EXPECT_FALSE(host->has_platform("example"));
}

// 场景:外部平台已连接(连接程序声明了 commands);用户装一个带命令的插件,过一会儿停用它。
// 期望:装好对账后连接程序收到带 /demo:fix 的新命令表,停用后收到不带它的表;没有变化的对账不发;
// 全程不重启连接程序。
// 回归:命令表只在连接程序启动时发一次,插件指令加进去后装卸插件都会过期。
TEST_F(ImChannelPluginEndToEnd, CommandTableFollowsInstalledPlugins) {
    plugins::ScopedProcessPluginCatalog catalog({get_acecode_dir(), {}, std::nullopt});
    install_plugin({"--rich", "--no-inbound"});
    start_host();
    ImChannelPlatformSync sync(*host, im_channel_plugins_root(), std::chrono::hours(1));
    host->platform("example").set_enabled(true);
    ASSERT_TRUE(wait_until([&] { return connected(); })) << platform().dump();
    // 每次收到的命令表里有没有 /demo:fix。
    const auto tables = [this] {
        std::vector<bool> out;
        std::ifstream in(log, std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            const auto frame = json::parse(line, nullptr, false);
            if (!frame.is_object() || frame.value("method", "") != "set_commands") continue;
            bool found = false;
            for (const auto& item : frame["params"]["commands"]) found = found || item.value("fill", "") == "/demo:fix ";
            out.push_back(found);
        }
        return out;
    };
    ASSERT_TRUE(wait_until([&] { return tables().size() == 1; })) << frames();

    const auto src = home / "demo-src";
    fs::create_directories(src / ".acecode-plugin");
    fs::create_directories(src / "commands");
    std::ofstream(src / ".acecode-plugin" / "plugin.json", std::ios::binary) << R"({"name":"demo","version":"1.0.0"})";
    std::ofstream(src / "commands" / "fix.md", std::ios::binary) << "---\ndescription: Fix\n---\nFix $ARGUMENTS\n";
    const auto installed = plugins::install_plugin_from_directory(get_acecode_dir(), src, {});
    ASSERT_TRUE(installed.ok) << installed.error;
    plugins::invalidate_process_plugin_catalog();
    sync.sync_now();
    ASSERT_TRUE(wait_until([&] { return tables().size() == 2; })) << frames();
    sync.sync_now();

    ASSERT_TRUE(plugins::set_plugin_enabled(get_acecode_dir(), "demo", false));
    plugins::invalidate_process_plugin_catalog();
    sync.sync_now();
    ASSERT_TRUE(wait_until([&] { return tables().size() == 3; })) << frames();
    EXPECT_EQ(tables(), (std::vector<bool>{false, true, false}));
    EXPECT_FALSE(logged(R"("method":"shutdown")"));
}

// 场景:插件的通道清单把卡片名与说明交给插件选项;装好后不改选项,再在插件详情里把名称改成「内部消息」。
// 期望:一开始卡片名是选项默认值「示例频道」、说明取清单;改选项后不重启宿主,卡片名跟着变;
// 被清单点名的显示名称出现在快照里,其它选项(token)仍然不出现。
TEST_F(ImChannelPluginEndToEnd, PluginOptionsRenameTheChannelCard) {
    start_host();
    plugins::ScopedProcessPluginCatalog catalog({get_acecode_dir(), {}, std::nullopt});
    ImChannelPlatformSync sync(*host, im_channel_plugins_root(), std::chrono::hours(1));
    const auto installed = plugins::install_plugin_from_directory(get_acecode_dir(), write_channel_plugin(true), {});
    ASSERT_TRUE(installed.ok) << installed.error;
    sync.sync_now();
    ASSERT_TRUE(host->has_platform("example"));
    EXPECT_EQ(platform().value("label", ""), "示例频道");
    EXPECT_EQ(platform().value("description", ""), "清单里的说明");

    ASSERT_TRUE(plugins::set_plugin_options(get_acecode_dir(), "chat",
                                            json{{"token", "hidden-token"}, {"displayName", "内部消息"}}));
    plugins::invalidate_process_plugin_catalog();
    sync.sync_now();
    EXPECT_EQ(platform().value("label", ""), "内部消息");
    EXPECT_EQ(host->snapshot().dump().find("hidden-token"), std::string::npos);
}

// 场景:插件声明全部富消息能力;用户发来一句话,模型要调用一个需要确认的工具,插件把权限卡片上的
// 「允许」按下(入站带 card_action),工具执行后模型写出 200 字以上的答复(默认只发最后一条时,
// 写够 200 字才推草稿)。
// 期望:initialize 带 host_features、初始化后收到 set_commands;权限请求是 permission 卡片,按下后
// 工具真的执行,卡片收到 closed 更新;回复先以 stream_delta 推草稿,再以带同一 stream_id 的 send_text 定稿。
TEST_F(ImChannelPluginEndToEnd, RichPluginStreamsAndApprovesThroughCards) {
    std::atomic<int> calls{0};
    ToolDef def;
    def.name = "deploy_preview";
    def.description = "deploy a preview build";
    def.parameters = json{{"type", "object"}, {"properties", json::object()}};
    ASSERT_TRUE(tools.register_tool(ToolImpl{def, [&](const std::string&, const ToolContext&) {
        ++calls;
        return ToolResult{"deployed", true};
    }, false}));
    install_plugin({"--rich", "--press-cards"});
    std::string reply = "部署完成";
    for (int i = 0; i < 100; ++i) reply += "正常";
    provider->push_tool_call("deploy_preview", "{}", "call-1");
    provider->push_text(reply);
    start_host();
    host->platform("example").set_enabled(true);

    ASSERT_TRUE(wait_until([&] { return calls.load() == 1; })) << frames();
    ASSERT_TRUE(wait_until([&] { return sent("private", "me", reply); })) << frames();
    EXPECT_TRUE(logged(R"("host_features":["text_stream","cards","card_actions","commands","image_cards","split_question_cards","session_id_tag"])")) << frames();
    EXPECT_TRUE(logged(R"("method":"set_commands")"));

    std::string permission_card, stream_id;
    bool closed = false, delta = false;
    std::ifstream in(log, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        const auto frame = json::parse(line, nullptr, false);
        if (!frame.is_object()) continue;
        const auto method = frame.value("method", "");
        const auto params = frame.value("params", json::object());
        if (method == "send_card" && params["card"].value("type", "") == "permission")
            permission_card = params["card"].value("id", "");
        if (method == "update_card" && params.value("card_id", "") == permission_card &&
            params.value("state", "") == "closed")
            closed = true;
        if (method == "send_text" && params.value("text", "") == reply) stream_id = params.value("stream_id", "");
        if (method == "stream_delta" && params.value("text", "").find("部署") != std::string::npos) delta = true;
    }
    EXPECT_FALSE(permission_card.empty()) << frames();
    EXPECT_TRUE(closed) << frames();
    EXPECT_TRUE(delta) << frames();
    EXPECT_FALSE(stream_id.empty()) << frames();
}

// 场景:装好一个带 SessionStart 钩子的插件,用户在安装后的确认里点了「信任」。
// 期望:信任之前报告里 hooks.pending 为 1(页面据此弹确认,钩子不会运行);信任之后为 0,
// 再问一次没有新的可信任;停用的插件不算待信任(它的钩子不加载)。
TEST_F(ImChannelPluginEndToEnd, PluginHooksStayPendingUntilTheUserTrustsThem) {
    plugins::ScopedProcessPluginCatalog catalog({get_acecode_dir(), {}, std::nullopt});
    ASSERT_TRUE(plugins::install_plugin_from_directory(get_acecode_dir(), write_channel_plugin(), {}).ok);
    const auto pending = [] {
        const auto report = plugins::installed_plugin_report(get_acecode_dir(), "chat");
        return report ? (*report)["hooks"].value("pending", -1) : -1;
    };
    EXPECT_EQ(pending(), 1);
    EXPECT_EQ(plugins::pending_plugin_hook_counts().count("chat"), 1u);

    set_chat_enabled(false);
    EXPECT_EQ(pending(), 0);
    set_chat_enabled(true);
    EXPECT_EQ(pending(), 1);

    EXPECT_EQ(plugins::trust_installed_plugin_hooks("chat"), 1);
    EXPECT_EQ(pending(), 0);
    EXPECT_TRUE(plugins::pending_plugin_hook_counts().empty());
    EXPECT_EQ(plugins::trust_installed_plugin_hooks("chat"), 0);
}

// 场景:daemon 运行期间,别的进程(另一个 daemon、命令行、插件钩子)往连接器目录放了一份清单,
// 过一会儿又删掉;本 daemon 没有收到任何请求。
// 期望:后台对账自己发现:平台出现,清单删掉后平台消失。
// 回归保护:桌面版每个工作区一个 daemon,只有装插件的那个会被页面操作触发对账,其余的靠这条后台检查。
TEST_F(ImChannelPluginEndToEnd, BackgroundSyncNoticesConnectorDirectoryChanges) {
    start_host();
    ImChannelPlatformSync sync(*host, im_channel_plugins_root(), milliseconds(30));
    sync.start();
    EXPECT_FALSE(host->has_platform("example"));

    const auto manifest = write_connector_manifest({"--no-inbound"});
    ASSERT_TRUE(wait_until([&] { return host->has_platform("example"); }));
    EXPECT_EQ(platform().value("label", ""), "Example IM");

    // 后台每 30 毫秒读一次清单;Windows 上正好读着时删不掉,重试即可。
    ASSERT_TRUE(wait_until([&] {
        std::error_code ec;
        return fs::remove(manifest, ec);
    }));
    ASSERT_TRUE(wait_until([&] { return !host->has_platform("example"); }));
    sync.stop();
}

} // namespace
} // namespace acecode::daemon

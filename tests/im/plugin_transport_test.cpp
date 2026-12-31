#include <gtest/gtest.h>

#include "im/plugin/plugin_transport.hpp"
#include "utils/utf8_path.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

// 外部平台插件传输层(openspec add-channel-platform-plugins D3):用 tests/channels/helpers 里的
// fake_channel_plugin 走真实的子进程与 stdio 管道,验证 initialize、状态与入站映射、请求 / 响应、
// 单向通知、需要登录、崩溃后退避重启、协议版本不兼容与正常停止。

namespace acecode::im::plugin {
namespace {

bool wait_until(const std::function<bool()>& ready, std::chrono::milliseconds timeout = std::chrono::seconds(10)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (ready()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return ready();
}

std::filesystem::path scratch_dir() {
    std::random_device rd;
    const auto dir = std::filesystem::temp_directory_path() / ("acecode-plugin-transport-" + std::to_string(rd()));
    std::filesystem::create_directories(dir);
    return dir;
}

std::vector<nlohmann::json> read_log(const std::filesystem::path& path) {
    std::vector<nlohmann::json> frames;
    std::ifstream in(path, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        const auto frame = nlohmann::json::parse(line, nullptr, false);
        if (frame.is_object()) frames.push_back(frame);
    }
    return frames;
}

bool logged(const std::filesystem::path& path, const std::string& method) {
    for (const auto& frame : read_log(path))
        if (frame.value("method", std::string{}) == method) return true;
    return false;
}

class PluginTransportTest : public ::testing::Test {
protected:
    void SetUp() override { dir = scratch_dir(); }
    void TearDown() override {
        if (transport) transport->stop();
        transport.reset();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void start(std::vector<std::string> extra_args, nlohmann::json settings = nlohmann::json::object(),
               nlohmann::json commands = nlohmann::json::array()) {
        PluginTransportOptions options;
        options.commands = std::move(commands);
        options.platform = "example";
        options.command = ACECODE_FAKE_CHANNEL_PLUGIN_PATH;
        options.args = {"--log", path_to_utf8(dir / "frames.log"), "--counter", path_to_utf8(dir / "starts.log")};
        for (auto& arg : extra_args) options.args.push_back(std::move(arg));
        options.cwd = path_to_utf8(dir);
        options.settings = std::move(settings);
        options.initial_backoff = std::chrono::milliseconds(50);
        options.max_backoff = std::chrono::milliseconds(200);
        options.initialize_timeout = std::chrono::seconds(5);
        transport = std::make_unique<PluginTransport>(std::move(options));
        TransportCallbacks callbacks;
        callbacks.on_inbound = [this](Inbound inbound) {
            std::lock_guard<std::mutex> lock(mu);
            inbound_log.push_back(std::move(inbound));
        };
        callbacks.on_status = [this](const TransportStatus& status) {
            std::lock_guard<std::mutex> lock(mu);
            states.push_back(status.state);
        };
        transport->start(std::move(callbacks));
    }

    std::size_t inbound_count() {
        std::lock_guard<std::mutex> lock(mu);
        return inbound_log.size();
    }
    int start_count() {
        std::ifstream in(dir / "starts.log", std::ios::binary);
        int lines = 0;
        std::string line;
        while (std::getline(in, line)) ++lines;
        return lines;
    }

    std::filesystem::path dir;
    std::unique_ptr<PluginTransport> transport;
    std::mutex mu;
    std::vector<Inbound> inbound_log;
    std::vector<LinkState> states;
};

// 场景:插件正常启动,报告已连接,随后推一条自聊消息和一条关注群的消息。
// 期望:状态带上账号与显示名、能力取自 initialize 结果;入站的 platform / account 由 ACECode 补齐
// (插件伪造的 platform 字段被忽略),群消息带群名、点名标记与发送时间。
TEST_F(PluginTransportTest, InitializeReportsStatusCapabilitiesAndInbound) {
    start({}, {{"watched_groups", {"g1"}}});
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Connected; }));
    const auto status = transport->status();
    EXPECT_EQ(status.account, "me");
    EXPECT_EQ(status.display_name, "测试用户");
    EXPECT_EQ(transport->capabilities().max_text_units, 3000u);
    EXPECT_TRUE(transport->capabilities().supports_typing);

    ASSERT_TRUE(wait_until([this] { return inbound_count() >= 2; }));
    std::lock_guard<std::mutex> lock(mu);
    const auto& self = inbound_log[0];
    EXPECT_EQ(self.address.platform, "example");
    EXPECT_EQ(self.address.account, "me");
    EXPECT_EQ(self.address.kind, ChatKind::Private);
    EXPECT_EQ(self.text, "hello");
    EXPECT_EQ(self.timestamp_ms, 1761300000000LL);
    const auto& group = inbound_log[1];
    EXPECT_EQ(group.address.kind, ChatKind::Group);
    EXPECT_EQ(group.address.chat, "g1");
    EXPECT_EQ(group.chat_name, "测试群");
    EXPECT_TRUE(group.mentioned);
    EXPECT_EQ(group.sender_name, "Bob");

    const auto initialize = read_log(dir / "frames.log").front();
    EXPECT_EQ(initialize.value("method", ""), "initialize");
    EXPECT_EQ(initialize["params"].value("protocol_version", 0), kProtocolVersion);
    EXPECT_EQ(initialize["params"]["settings"]["watched_groups"][0], "g1");
}

// 场景:发文字成功 / 被平台拒绝,发文件(插件不支持),设置“正在输入”,配置与自定义操作。
// 期望:结果按 outcome 映射;set_typing 是不带 id 的单向通知;configure 带上新设置。
TEST_F(PluginTransportTest, RequestsMapResultsAndTypingIsANotification) {
    start({"--no-inbound"});
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Connected; }));
    Address to;
    to.platform = "example";
    to.account = "me";
    to.chat = "me";
    to.sender = "me";
    EXPECT_EQ(transport->send_text(to, "你好", nlohmann::json::object()).outcome, SendOutcome::Sent);
    const auto rejected = transport->send_text(to, "reject", nlohmann::json::object());
    EXPECT_EQ(rejected.outcome, SendOutcome::Failed);
    EXPECT_EQ(rejected.error, "rejected by platform");
    EXPECT_FALSE(transport->send_file(to, dir / "a.txt", "a.txt", "text/plain", nlohmann::json::object()).ok());

    transport->set_typing(to, true);
    ASSERT_TRUE(wait_until([this] { return logged(dir / "frames.log", "set_typing"); }));
    for (const auto& frame : read_log(dir / "frames.log"))
        if (frame.value("method", std::string{}) == "set_typing") EXPECT_FALSE(frame.contains("id"));

    transport->action("configure", {{"watched_groups", {"g2"}}});
    EXPECT_EQ(transport->action("login", nlohmann::json::object()).value("name", ""), "login");
}

// 场景:插件启动后报告需要登录(例如被别处登录踢下线),用户点了登录。
// 期望:状态是 Failed + retry_stopped,extra.login_required 为真;login 操作之后变回已连接。
TEST_F(PluginTransportTest, LoginRequiredUntilTheLoginAction) {
    start({"--login-required", "--no-inbound"});
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Failed; }));
    auto status = transport->status();
    EXPECT_TRUE(status.retry_stopped);
    EXPECT_TRUE(status.extra.value("login_required", false));
    transport->action("login", nlohmann::json::object());
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Connected; }));
    EXPECT_FALSE(transport->status().extra.value("login_required", false));
}

// 场景:插件前两次启动都在回复 initialize 后崩溃退出。
// 期望:传输层报告 retrying 并按退避重启子进程,第三次起正常连接。
TEST_F(PluginTransportTest, CrashedPluginIsRestartedWithBackoff) {
    start({"--crash-times", "2", "--no-inbound"});
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Connected; }));
    EXPECT_EQ(start_count(), 3);
    std::lock_guard<std::mutex> lock(mu);
    EXPECT_NE(std::find(states.begin(), states.end(), LinkState::Retrying), states.end());
}

// 场景:插件报告了不兼容的协议版本。
// 期望:不进入已连接,状态 retrying 且原因里写明版本不兼容;发消息直接失败而不是挂住。
TEST_F(PluginTransportTest, IncompatibleProtocolVersionNeverConnects) {
    start({"--version", "2", "--no-inbound"});
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Retrying; }));
    EXPECT_NE(transport->status().detail.find("版本"), std::string::npos) << transport->status().detail;
    Address to;
    to.platform = "example";
    to.account = "me";
    to.chat = "me";
    to.sender = "me";
    EXPECT_FALSE(transport->send_text(to, "hi", nlohmann::json::object()).ok());
}

// 场景:正常连接后停止。
// 期望:先发 shutdown,stop 在超时之内返回,之后状态为 Stopped。
TEST_F(PluginTransportTest, StopSendsShutdownAndReturnsPromptly) {
    start({"--no-inbound"});
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Connected; }));
    const auto began = std::chrono::steady_clock::now();
    transport->stop();
    EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::seconds(5));
    EXPECT_EQ(transport->status().state, LinkState::Stopped);
    EXPECT_TRUE(logged(dir / "frames.log", "shutdown"));
}

// 场景:插件启动时拉起了一个常驻子进程(真实插件会拉起自己的后台服务),子进程继承了插件的
// stdout 写端;然后用户点「取消连接」。
// 期望:插件响应 shutdown 退出后 stop 就返回,不等那个子进程。
// 回归:reader 一直阻塞在读 stdout 上等 EOF,而写端还在子进程手里,stop 卡到子进程退出为止;
// 真进程联调时「取消连接」的请求挂了两分钟以上。子进程睡 15 秒,远大于 5 秒的断言门槛。
TEST_F(PluginTransportTest, StopDoesNotWaitForAChildProcessHoldingThePipe) {
    start({"--no-inbound", "--spawn-holder", "15000"});
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Connected; }));
    const auto began = std::chrono::steady_clock::now();
    transport->stop();
    EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::seconds(5));
    EXPECT_EQ(transport->status().state, LinkState::Stopped);
}

// 场景:插件拉起常驻子进程后崩溃退出(回复 initialize 后立刻退出),子进程仍持有 stdout 写端。
// 期望:传输层照样发现插件退出并重启,第二次启动正常连接。
// 回归:只靠管道 EOF 判断退出时,崩溃要等子进程也退出才被发现,期间通道一直显示已连接却收发不了。
TEST_F(PluginTransportTest, CrashIsDetectedWhileAChildProcessHoldsThePipe) {
    start({"--crash-times", "1", "--no-inbound", "--spawn-holder", "15000"});
    ASSERT_TRUE(wait_until([this] { return start_count() >= 2 && transport->status().state == LinkState::Connected; }));
    EXPECT_EQ(start_count(), 2);
}

// 场景:用户在设置页打开通道(set_user_initiated(true)),插件第一次启动后崩溃被重启;另一次是自动恢复。
// 期望:第一次 initialize 带 reason=user,崩溃重启后的 initialize 带 reason=auto;未设置时也是 auto。
// 插件据此只在用户明确打开时重建自己的长连接,自动恢复时不去抢别处登录的账号。
TEST_F(PluginTransportTest, InitializeReasonIsUserOnlyForTheFirstStartAfterTheUserConnects) {
    PluginTransportOptions options;
    options.platform = "example";
    options.command = ACECODE_FAKE_CHANNEL_PLUGIN_PATH;
    options.args = {"--log", path_to_utf8(dir / "frames.log"), "--counter", path_to_utf8(dir / "starts.log"),
                    "--crash-times", "1", "--no-inbound"};
    options.cwd = path_to_utf8(dir);
    options.initial_backoff = std::chrono::milliseconds(50);
    options.max_backoff = std::chrono::milliseconds(200);
    transport = std::make_unique<PluginTransport>(std::move(options));
    transport->set_user_initiated(true);
    transport->start({});
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Connected; }));
    std::vector<std::string> reasons;
    for (const auto& frame : read_log(dir / "frames.log"))
        if (frame.value("method", std::string{}) == "initialize") reasons.push_back(frame["params"].value("reason", ""));
    EXPECT_EQ(reasons, (std::vector<std::string>{"user", "auto"}));
}

// 场景:插件启动后发现自己跑不起来(例如本机没有它要的运行环境),报一条失败状态就退出,
// 没有回复 initialize。
// 期望:卡片上看到的是插件给的说明,而不是笼统的「插件进程已退出」;仍按退避重试。
// 回归:初始化完成前的事件只在初始化成功后补发,插件直接退出时说明会丢掉。
TEST_F(PluginTransportTest, FailureReportedBeforeInitializeIsShown) {
    start({"--refuse", "python 3.10 is required"});
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Retrying; }));
    EXPECT_EQ(transport->status().detail, "python 3.10 is required");
}

#ifdef _WIN32
// 场景:插件的 Windows 入口是批处理文件,安装目录带空格(用户名带空格时数据目录就是这样),
// 参数里也有带空格的路径。
// 期望:批处理照常启动,参数原样传到它拉起的程序,通道连上;停止时先收到 shutdown。
// 回归:以前拼成 cmd /c "脚本" ... "参数",引号多于两个时 cmd 剥掉首尾引号,脚本路径从空格处截断,
// 报「不是内部或外部命令」。
TEST_F(PluginTransportTest, BatchEntryStartsFromAFolderWithSpaces) {
    const auto folder = dir / "Zhang San" / "my plugin";
    std::filesystem::create_directories(folder);
    const auto entry = folder / "connector.cmd";
    std::ofstream(entry, std::ios::binary) << "@echo off\r\n\"" << ACECODE_FAKE_CHANNEL_PLUGIN_PATH << "\" %*\r\n";
    PluginTransportOptions options;
    options.platform = "example";
    options.command = path_to_utf8(entry);
    options.args = {"--log", path_to_utf8(folder / "frames.log"), "--name", "Zhang San", "--no-inbound"};
    options.cwd = path_to_utf8(folder);
    options.initial_backoff = std::chrono::milliseconds(50);
    transport = std::make_unique<PluginTransport>(std::move(options));
    transport->start({});
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Connected; }))
        << transport->status().detail;
    EXPECT_EQ(transport->status().display_name, "Zhang San");
    transport->stop();
    EXPECT_TRUE(logged(folder / "frames.log", "shutdown"));
}
#endif

// 场景:插件在 initialize 里声明全部富消息能力;宿主随后发命令表、卡片、卡片更新、流式草稿与定稿。
// 期望:initialize 带 host_features;能力解析为流式(间隔低于下限按 100 毫秒)、全部卡片类型、命令表;
// 初始化后立即收到 set_commands;send_card / update_card 是带 id 的请求(插件回空对象也算送达);
// stream_delta / stream_discard 是不带 id 的单向通知;定稿是带 stream_id 的 send_text。
TEST_F(PluginTransportTest, RichMessagesUseTheDocumentedFrames) {
    start({"--rich", "--no-inbound"}, nlohmann::json::object(),
          nlohmann::json::array({{{"name", "/status"}, {"command", "/status"}}}));
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Connected; }));
    const auto caps = transport->capabilities();
    EXPECT_TRUE(caps.text_stream);
    EXPECT_EQ(caps.stream_interval_ms, 100u);
    EXPECT_EQ(caps.card_types, parse_plugin_capabilities({{"cards", true}}).card_types);
    EXPECT_TRUE(caps.commands);
    ASSERT_TRUE(wait_until([this] { return logged(dir / "frames.log", "set_commands"); }));

    Address to;
    to.platform = "example";
    to.account = "me";
    to.chat = "me";
    to.sender = "me";
    EXPECT_EQ(transport->send_card(to, {{"acecode", "card/1"}, {"type", "notice"}, {"id", "c_1"}}, nlohmann::json::object())
                  .outcome,
              SendOutcome::Sent);
    EXPECT_TRUE(transport->update_card(to, {{"card_id", "c_1"}, {"type", "notice"}, {"state", "closed"}}).ok());
    transport->stream_delta(to, {{"stream_id", "s_1"}, {"seq", 1}, {"offset", 0}, {"text", "你"}});
    transport->stream_discard(to, {{"stream_id", "s_1"}, {"reason", "ended"}});
    EXPECT_TRUE(transport->send_stream_final(to, "你好", nlohmann::json::object(), "s_1").ok());
    ASSERT_TRUE(wait_until([this] { return logged(dir / "frames.log", "stream_discard"); }));

    const auto frames = read_log(dir / "frames.log");
    EXPECT_EQ(frames.front()["params"]["host_features"],
              nlohmann::json::array({"text_stream", "cards", "card_actions", "commands", "image_cards",
                                     "split_question_cards", "session_id_tag"}));
    bool final_has_stream = false;
    for (const auto& frame : frames) {
        const auto method = frame.value("method", std::string{});
        if (method == "stream_delta" || method == "stream_discard" || method == "set_commands")
            EXPECT_FALSE(frame.contains("id")) << method;
        if (method == "send_card" || method == "update_card") EXPECT_TRUE(frame.contains("id")) << method;
        if (method == "stream_delta") EXPECT_EQ(frame["params"]["address"].value("chat", ""), "me");
        if (method == "send_text") final_has_stream = frame["params"].value("stream_id", "") == "s_1";
    }
    EXPECT_TRUE(final_has_stream);
}

// 场景:连接程序运行期间命令表变了(用户装了插件),随后又用同一张表重复调用几次。
// 期望:不重启连接程序,新表再发一次;内容没变时不重复发。
TEST_F(PluginTransportTest, CommandTableIsSentAgainOnlyWhenItChanges) {
    const auto table = [](const std::string& name) {
        return nlohmann::json::array({{{"name", name}, {"command", name}}});
    };
    const auto received = [this] {
        std::vector<std::string> names;
        for (const auto& frame : read_log(dir / "frames.log"))
            if (frame.value("method", "") == "set_commands")
                names.push_back(frame["params"]["commands"][0].value("name", ""));
        return names;
    };
    start({"--rich", "--no-inbound"}, nlohmann::json::object(), table("/old"));
    ASSERT_TRUE(wait_until([&] { return received().size() == 1; }));
    transport->set_commands(table("/old"));
    transport->set_commands(table("/new"));
    transport->set_commands(table("/new"));
    transport->set_commands(table("/newer"));
    ASSERT_TRUE(wait_until([&] { return received().size() == 3; }));
    EXPECT_EQ(received(), (std::vector<std::string>{"/old", "/new", "/newer"}));
    EXPECT_EQ(start_count(), 1);
}

// 场景:没声明 commands 能力的连接程序,命令表变了。
// 期望:它从头到尾收不到 set_commands(收到不认识的方法可能会出错)。
TEST_F(PluginTransportTest, CommandTableIsNotSentWithoutTheCapability) {
    start({"--no-inbound"}, nlohmann::json::object(), nlohmann::json::array({{{"name", "/old"}}}));
    ASSERT_TRUE(wait_until([this] { return transport->status().state == LinkState::Connected; }));
    transport->set_commands(nlohmann::json::array({{{"name", "/new"}}}));
    Address to;
    to.platform = "example";
    to.account = "me";
    to.chat = "me";
    to.sender = "me";
    // 同一条队列里后发的消息已经送达,说明前面没有漏看的 set_commands。
    ASSERT_TRUE(transport->send_text(to, "hi", nlohmann::json::object()).ok());
    EXPECT_FALSE(logged(dir / "frames.log", "set_commands"));
}

// 场景:各种写法的 capabilities:cards 为数组(含未知类型与重复)、为 true、缺省;间隔越界;
// 图片上限声明得比一帧还大、或者不声明。
// 期望:只留认识的类型、按定义顺序不重复;true 使用通用提问;缺省没有卡片也没有流式;间隔夹在 100–5000;
// 图片上限最多 960 KiB(一帧 1 MiB 减去留给其它字段的 64 KiB),不声明时也是它。
// 回归:全局图片上限调到 1 MiB 以上时,大图卡片超过一帧,整条发送失败、也不退回文字。
TEST(PluginCapabilitiesParse, CardsAndStreamIntervalAreNormalized) {
    const auto some = parse_plugin_capabilities(
        {{"cards", {"question", "nonsense", "permission", "question"}}, {"stream_interval_ms", 99999}});
    EXPECT_EQ(some.card_types, (std::vector<std::string>{"permission", "question"}));
    EXPECT_EQ(some.stream_interval_ms, 5000u);
    EXPECT_FALSE(some.text_stream);
    // 会话 id 标签要插件明确声明才开。
    EXPECT_FALSE(some.session_id_tag);
    EXPECT_TRUE(parse_plugin_capabilities({{"session_id_tag", true}}).session_id_tag);
    EXPECT_EQ(parse_plugin_capabilities({{"cards", true}}).card_types,
              (std::vector<std::string>{"notice", "permission", "question", "next_step", "menu", "list",
                                        "choice", "status", "image"}));
    const auto split = parse_plugin_capabilities({{"cards", {"question_multi", "question_single", "question_multi"}}});
    EXPECT_EQ(split.card_types, (std::vector<std::string>{"question_single", "question_multi"}));
    EXPECT_EQ(parse_plugin_capabilities({{"max_image_base64_bytes", 65536}}).max_image_base64_bytes, 65536u);
    EXPECT_EQ(parse_plugin_capabilities({{"max_image_base64_bytes", 5 * 1024 * 1024}}).max_image_base64_bytes,
              960u * 1024u);
    EXPECT_EQ(parse_plugin_capabilities(nlohmann::json::object()).max_image_base64_bytes, 960u * 1024u);
    const auto none = parse_plugin_capabilities(nlohmann::json::object());
    EXPECT_FALSE(none.has_cards());
    EXPECT_EQ(none.stream_interval_ms, 300u);
}

// 场景:入站消息带卡片按钮来源;另一条的 card_action 格式不对(card_id 不是字符串)。
// 期望:前者保留 card_id / action_id;后者当作用户自己打的字(card_action 为空),消息本身照收。
TEST(PluginInboundParse, CardActionIsKeptOnlyWhenWellFormed) {
    Inbound out;
    ASSERT_TRUE(parse_plugin_inbound({{"address", {{"kind", "private"}, {"chat", "me"}, {"sender", "me"}}},
                                      {"message_id", "1"},
                                      {"text", "/approve 7"},
                                      {"card_action", {{"card_id", "c_abc"}, {"action_id", "approve"}}}},
                                     "example", "me", out));
    EXPECT_EQ(out.card_action.value("card_id", ""), "c_abc");
    EXPECT_EQ(out.card_action.value("action_id", ""), "approve");
    ASSERT_TRUE(parse_plugin_inbound({{"address", {{"kind", "private"}, {"chat", "me"}, {"sender", "me"}}},
                                      {"message_id", "2"},
                                      {"text", "/approve 7"},
                                      {"card_action", {{"card_id", 5}}}},
                                     "example", "me", out));
    EXPECT_FALSE(out.card_action.is_object());
}

// 场景:插件给的入站地址不合法(私聊 chat 与 sender 不同、缺 message_id)。
// 期望:解析拒绝,不交给核心。
TEST(PluginInboundParse, RejectsInvalidAddresses) {
    Inbound out;
    EXPECT_FALSE(parse_plugin_inbound({{"address", {{"kind", "private"}, {"chat", "a"}, {"sender", "b"}}},
                                       {"message_id", "1"}},
                                      "example", "me", out));
    EXPECT_FALSE(parse_plugin_inbound({{"address", {{"kind", "group"}, {"chat", "g"}, {"sender", "b"}}}}, "example",
                                      "me", out));
    EXPECT_TRUE(parse_plugin_inbound({{"address", {{"kind", "group"}, {"chat", "g"}, {"sender", "b"}}},
                                      {"message_id", "1"},
                                      {"from_self", true}},
                                     "example", "me", out));
    EXPECT_TRUE(out.from_self);
    EXPECT_FALSE(out.mentioned);
}

} // namespace
} // namespace acecode::im::plugin

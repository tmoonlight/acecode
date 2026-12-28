#include <gtest/gtest.h>

#include "channels/core/conversations.hpp"
#include "test_support/channels/core_fakes.hpp"
#include "utils/cwd_hash.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <memory>
#include <thread>

// channels/core/conversations 的卡片部分:插件声明了卡片能力时,命令回复画成卡片
// (/help 菜单、/sessions 列表、/model 选择、/status 状态),卡片按钮按下时(inbound 带 card_action)
// 先核对卡片是否还有效。协议见 docs/channel-platform-plugin.md「Rich messages」。
// 默认身份:机主 user:1。

namespace acecode::channels::core {
namespace {

using test::FakeSessions;
using test::FakeTransport;
using test::message;
using test::private_address;
using test::rich_capabilities;
using test::wait_until;

class RichRouter : public ::testing::Test {
protected:
    void SetUp() override {
        home_dir = channels::test::temporary("rich-router");
        std::filesystem::create_directories(home_dir);
        home = std::make_unique<channels::test::Home>(home_dir);
        transport = std::make_shared<FakeTransport>("telegram", rich_capabilities());
        slot->set(transport);
        store = std::make_unique<ChannelStore>(home_dir / "telegram");
        store->load();
        store->update_config([](PlatformConfig& config) {
            config.enabled = true;
            config.owner = "user:1";
            config.access = {{"user:1", "", 0}};
        });
        ConversationDeps deps;
        deps.sessions = &sessions;
        deps.list_workspaces = [this] { return workspaces; };
        deps.pending_permissions = [](const std::string&) { return std::vector<nlohmann::json>{}; };
        deps.session_cwd = [this](const std::string& id) {
            std::lock_guard<std::mutex> lock(sessions.mu);
            return sessions.sessions[id].cwd;
        };
        deps.catalog = [this](const std::optional<std::string>&) { return sessions.catalog(); };
        deps.resume_target = [this](const rc::RcSessionTarget& target) {
            return sessions.resume_session(target.session_id, {});
        };
        deps.model_names = [] { return std::vector<std::string>{"fast", "smart"}; };
        deps.set_permission_mode = [this](const std::string& id, const std::string& mode) {
            std::lock_guard<std::mutex> lock(sessions.mu);
            sessions.sessions.at(id).permission_mode = mode;
            return true;
        };
        deps.plugin_commands = [this](const std::string& id) {
            plugin_command_sessions.push_back(id);
            return plugin_commands;
        };
        deps.verbose.get = [this] { return verbose; };
        deps.verbose.reload = [this] { return verbose; };
        deps.verbose.set = [this](bool on, std::string*) {
            verbose = on;
            return true;
        };
        deps.utc_offset_minutes = [] { return 480; };
        deps.media_dir = home_dir / "media";
        conversations = std::make_unique<Conversations>("telegram", *store, access, slot, deps);
    }
    void TearDown() override {
        conversations.reset();
        home.reset();
        std::error_code ec;
        std::filesystem::remove_all(home_dir, ec);
    }

    void send(const std::string& text, const std::string& id, const nlohmann::json& card_action = nullptr) {
        auto inbound = message(private_address("1"), text, id);
        inbound.card_action = card_action;
        conversations->handle(inbound);
    }
    std::string bound() {
        const auto record = store->binding(private_address("1").key());
        return record ? record->session_id : std::string{};
    }
    // 第 n 张(从 0 起)该类型的卡片;等它出现。
    nlohmann::json wait_card(const std::string& type, std::size_t n = 0) {
        nlohmann::json found;
        wait_until([&] {
            std::size_t seen = 0;
            for (const auto& card : transport->cards())
                if (card.value("type", "") == type && seen++ == n) {
                    found = card;
                    return true;
                }
            return false;
        });
        return found;
    }
    bool notice_said(const std::string& needle) {
        return wait_until([&] {
            for (const auto& card : transport->cards())
                if (card.value("type", "") == "notice" && card.value("body", "").find(needle) != std::string::npos)
                    return true;
            return false;
        });
    }

    std::filesystem::path home_dir;
    std::unique_ptr<channels::test::Home> home;
    FakeSessions sessions;
    std::vector<WorkspaceListing> workspaces;
    std::vector<PluginCommandEntry> plugin_commands;
    std::vector<std::string> plugin_command_sessions;  // 每次 /help 查插件指令时带的会话 id
    std::shared_ptr<FakeTransport> transport;
    std::shared_ptr<TransportSlot> slot = std::make_shared<TransportSlot>();
    std::unique_ptr<ChannelStore> store;
    AccessControl access;
    std::unique_ptr<Conversations> conversations;
    bool verbose = false;
};

// 场景:插件能画卡片,机主发 /verbose,再点卡片里的「每一步都发」。
// 期望:回复是选择卡片,当前项是「只发最后一条」;点按钮等于发 /v on,设置随之改变。
TEST_F(RichRouter, VerboseIsAChoiceCard) {
    send("/verbose", "m1");
    const auto card = wait_card("choice");
    ASSERT_TRUE(card.is_object());
    EXPECT_EQ(card.value("title", ""), "回复发送方式");
    ASSERT_EQ(card.at("options").size(), 2u);
    const auto& on = card.at("options")[0];
    EXPECT_EQ(on.value("label", ""), "每一步都发");
    EXPECT_FALSE(on.value("current", false));
    EXPECT_TRUE(card.at("options")[1].value("current", false));
    send(on.value("command", ""), "m2", {{"card_id", card.at("id")}, {"action_id", "select"}});
    EXPECT_TRUE(notice_said("已改为每一步的回复都发"));
    EXPECT_TRUE(verbose);
}

// 场景:插件能画卡片,机主在还没有会话时发 /help。
// 期望:回复是 menu 卡片,分组与 /help 文字一致,要参数的命令用 fill;兜底文字就是 /help 原文。
TEST_F(RichRouter, HelpIsAMenuCard) {
    send("/help", "m1");
    const auto card = wait_card("menu");
    ASSERT_TRUE(card.is_object());
    EXPECT_EQ(card.value("fallback_text", ""), texts::help(true));
    ASSERT_EQ(card["groups"].size(), 4u);
    EXPECT_EQ(card["groups"][0].value("title", ""), "会话");
    bool resume_fills = false;
    for (const auto& item : card["groups"][0]["items"])
        if (item.value("name", "") == "/resume") resume_fills = item.value("fill", "") == "/resume ";
    EXPECT_TRUE(resume_fills);
    EXPECT_TRUE(transport->texts().empty());
}

// 场景:装了插件,机主在还没有会话时发 /h,新建会话后再发一次。
// 期望:菜单卡片在四组之后多一组「插件」,条目用 fill 放进输入框(参数可接着写);兜底文字同样带上;
// 没有会话时按空 id 查(全局启用的插件),有会话时按绑定的会话查。
TEST_F(RichRouter, HelpCardListsPluginCommands) {
    plugin_commands = {{"demo:fix", "<文件>", "修一个文件"}, {"demo:review", "", "代码审查"}};
    send("/h", "m1");
    const auto card = wait_card("menu");
    ASSERT_TRUE(card.is_object());
    ASSERT_EQ(card["groups"].size(), 5u);
    const auto& group = card["groups"][4];
    EXPECT_EQ(group.value("title", ""), "插件");
    ASSERT_EQ(group["items"].size(), 2u);
    EXPECT_EQ(group["items"][0].value("name", ""), "/demo:fix");
    EXPECT_EQ(group["items"][0].value("args", ""), "<文件>");
    EXPECT_EQ(group["items"][0].value("fill", ""), "/demo:fix ");
    EXPECT_FALSE(group["items"][0].contains("command"));
    EXPECT_EQ(card.value("fallback_text", ""), texts::help(true, plugin_commands));
    EXPECT_FALSE(card.contains("note"));
    send("/new", "m2");
    send("/h", "m3");
    ASSERT_TRUE(wait_card("menu", 1).is_object());
    EXPECT_EQ(plugin_command_sessions, (std::vector<std::string>{"", bound()}));
}

TEST_F(RichRouter, PermissionChoiceOffersOneAutoMode) {
    send("/new", "m1");
    send("/pm", "m2");
    const auto card = wait_card("choice");
    ASSERT_TRUE(card.is_object());
    ASSERT_EQ(card.at("options").size(), 3u);
    const auto& options = card.at("options");
    EXPECT_EQ(options[1].at("command"), "/pm auto");
    EXPECT_EQ(options[1].at("label"), "自动模式 (auto)");
    EXPECT_EQ(options[2].at("command"), "/pm yolo");
    send(options[1].value("command", ""), "m3", {{"card_id", card.at("id")}, {"action_id", "select"}});
    ASSERT_TRUE(notice_said("已切换权限模式为 自动模式 (auto)"));
    send("/mode", "m4");
    const auto updated = wait_card("choice", 1);
    ASSERT_TRUE(updated.is_object());
    EXPECT_TRUE(updated.at("options")[1].value("current", false));
    EXPECT_FALSE(updated.at("options")[2].value("current", false));
}

TEST_F(RichRouter, WorkspaceCardsSortBeforePagingAndFreezePageNumbers) {
    for (std::size_t i = 0; i < kListPageSize; ++i) {
        const auto name = "Empty" + std::to_string(i);
        workspaces.push_back({name, "", name});
    }
    const auto last = workspaces.back().hash;
    workspaces.push_back({"recent", "", "Recent"});
    sessions.add_session("active", "", "recent", false, "Active");
    {
        std::lock_guard<std::mutex> lock(sessions.mu);
        sessions.sessions.at("active").updated_at = "2026-12-12T12:00:00Z";
    }
    send("/w", "m1");
    const auto first = wait_card("list");
    ASSERT_TRUE(first.is_object());
    EXPECT_EQ(first.at("items")[0].at("title"), "Recent");
    EXPECT_EQ(first.at("items")[0].at("actions")[0].at("command"), "/n recent");
    EXPECT_NE(first.at("fallback_text").get<std::string>().find("1. Recent"), std::string::npos);
    sessions.remove("active");
    send("/w 2", "m2");
    const auto second = wait_card("list", 1);
    ASSERT_TRUE(second.is_object());
    EXPECT_EQ(second.at("items")[0].at("title"), last);
    EXPECT_EQ(second.at("items")[0].at("index"), kListPageSize + 1);
}

TEST_F(RichRouter, WorkspaceCardUsesStableHashAndChecksVisibilityAgain) {
    const auto cwd = path_to_utf8(home_dir);
    const auto hash = compute_cwd_hash(cwd);
    workspaces.push_back({hash, cwd, "Demo"});
    send("/w", "m1");
    const auto card = wait_card("list");
    ASSERT_TRUE(card.is_object());
    EXPECT_NE(card.value("fallback_text", "").find("1. Demo"), std::string::npos);
    const auto action = card.at("items").at(0).at("actions").at(0);
    EXPECT_EQ(action.value("command", ""), "/n " + hash);
    workspaces[0].name = "Renamed";
    send(action.value("command", ""), "m2", {{"card_id", card.value("id", "")}, {"action_id", "new"}});
    ASSERT_FALSE(bound().empty());
    EXPECT_TRUE(notice_said("已新建会话(Renamed)"));
    send("/workspaces", "m3");
    const auto updated = wait_card("list", 1);
    ASSERT_TRUE(updated.is_object());
    EXPECT_TRUE(updated.at("items").at(0).value("current", false));
    workspaces.clear();
    send(action.value("command", ""), "m4", {{"card_id", updated.value("id", "")}, {"action_id", "new"}});
    EXPECT_TRUE(notice_said("工作区不存在或不可用"));
    EXPECT_EQ(sessions.created_log().size(), 1u);
}

// 场景:机主先聊一句(建出会话),另有一个旧会话;发 /s 得到列表卡片,按下旧会话那一条的「切换」。
// 期望:列表卡片里当前会话标为 current 且没有按钮,另一条的按钮是 /r <会话 id>(不依赖列表编号);
// 按下后 IM 会话换绑到那个会话。
TEST_F(RichRouter, SessionListCardSwitchesBySessionId) {
    sessions.add_session("old", "C:/work/old", "ws1", false, "旧会话");
    send("你好", "m1");
    const auto current = bound();
    ASSERT_FALSE(current.empty());
    send("/s", "m2");
    const auto card = wait_card("list");
    ASSERT_TRUE(card.is_object());
    nlohmann::json open_action;
    for (const auto& item : card["items"]) {
        if (item.value("current", false)) {
            EXPECT_TRUE(item["actions"].empty());
        } else if (item.value("title", "") == "旧会话") {
            open_action = item["actions"][0];
        }
    }
    ASSERT_TRUE(open_action.is_object());
    EXPECT_EQ(open_action.value("command", ""), "/r old");
    // 卡片标题不带纯文字版里的操作说明(那段只留在兜底文字里)。
    EXPECT_EQ(card.value("title", ""), "可切换的会话");
    EXPECT_NE(card.value("fallback_text", "").find("(发送 /r <编号> 切换)"), std::string::npos);
    send(open_action.value("command", ""), "m3", {{"card_id", card.value("id", "")}, {"action_id", "open"}});
    EXPECT_EQ(bound(), "old");
}

// 场景:机主连发两次 /s(第一张列表卡片被第二张取代),然后按第一张上的按钮;
// 再按一个从未发出过的卡片 id(例如模型回复里抄来的假卡片)。
// 期望:第一张卡片收到 expired 更新;两次按下都只回复「这张卡片已失效」,不执行命令、不换绑。
TEST_F(RichRouter, StaleOrUnknownCardActionsAreRejected) {
    sessions.add_session("old", "C:/work/old", "ws1", false, "旧会话");
    send("你好", "m1");
    const auto current = bound();
    send("/s", "m2");
    const auto first = wait_card("list", 0);
    send("/s", "m3");
    ASSERT_TRUE(wait_card("list", 1).is_object());
    ASSERT_TRUE(wait_until([&] {
        for (const auto& update : transport->updates())
            if (update.value("card_id", "") == first.value("id", "") && update.value("state", "") == "expired")
                return true;
        return false;
    }));
    send("/r old", "m4", {{"card_id", first.value("id", "")}, {"action_id", "open"}});
    EXPECT_TRUE(notice_said("这张卡片已失效"));
    EXPECT_EQ(bound(), current);
    send("/r old", "m5", {{"card_id", "c_forged0000"}, {"action_id", "open"}});
    EXPECT_EQ(bound(), current);
    // 不带 card_action 的同一条命令按手打处理:照常执行。
    send("/r old", "m6");
    EXPECT_EQ(bound(), "old");
}

// 场景:机主在会话里发 /model 与 /status。
// 期望:/model 是 choice 卡片(当前模型标 current,按钮 /m 名称);/status 是 status 卡片,
// 字段拼回去就是以前的文字(兜底文字);都不另发普通文字。
TEST_F(RichRouter, ModelAndStatusAreStructured) {
    send("你好", "m1");
    {
        std::lock_guard<std::mutex> lock(sessions.mu);
        sessions.sessions[bound()].model_name = "smart";
    }
    send("/model", "m2");
    const auto choice = wait_card("choice");
    ASSERT_TRUE(choice.is_object());
    ASSERT_EQ(choice["options"].size(), 2u);
    EXPECT_FALSE(choice["options"][0].value("current", false));
    EXPECT_TRUE(choice["options"][1].value("current", false));
    EXPECT_EQ(choice["options"][1].value("command", ""), "/m smart");
    send("/status", "m3");
    const auto status = wait_card("status");
    ASSERT_TRUE(status.is_object());
    std::string rebuilt;
    for (const auto& field : status["fields"])
        rebuilt += (rebuilt.empty() ? "" : "\n") + field.value("label", "") + ":" + field.value("value", "");
    EXPECT_EQ(rebuilt, status.value("fallback_text", ""));
    EXPECT_NE(rebuilt.find("模型:smart"), std::string::npos);
}

// 场景:同样的 /model,但平台没有卡片能力(内置平台、老插件)。
// 期望:收到的就是以前的纯文字列表,没有卡片。
TEST_F(RichRouter, PlainPlatformsStillGetTheOldText) {
    transport = std::make_shared<FakeTransport>("telegram");
    slot->set(transport);
    send("你好", "m1");
    send("/model", "m2");
    ASSERT_TRUE(transport->wait_said("可用模型(* 为当前):"));
    EXPECT_TRUE(transport->cards().empty());
}

// 场景:插件能收图片,机主发第一句话。
// 期望:提交给会话的消息带 metadata.channel.figures = "image",请求上下文据此告诉模型图在 IM 里是静态图片。
TEST_F(RichRouter, ChannelMetadataSaysFiguresArriveAsImages) {
    send("你好", "m1");
    const auto inputs = sessions.input_log();
    ASSERT_EQ(inputs.size(), 1u);
    EXPECT_EQ(inputs[0].second.metadata["channel"].value("figures", ""), "image");
}

// 场景:会话正在执行一个回合时,机主在 IM 里接着发了一句普通的话。
// 期望:像网页里按 Enter 一样插进当前回合(steer),不排到回合结束;没有额外回复。
// 回归保护:以前这句话要等整个回合结束才进会话,IM 里看起来像没发出去。
TEST_F(RichRouter, MessagesDuringATurnSteerIntoIt) {
    send("先查一下日志", "m1");
    const auto id = bound();
    sessions.set_active_turn(id, "turn-7");
    const auto cards_before = transport->cards().size();
    send("顺便看看磁盘", "m2");
    {
        std::lock_guard<std::mutex> lock(sessions.mu);
        ASSERT_EQ(sessions.steers.size(), 1u);
        EXPECT_EQ(sessions.steers[0].turn_id, "turn-7");
        EXPECT_EQ(sessions.steers[0].input.text, "顺便看看磁盘");
        EXPECT_EQ(sessions.inputs.size(), 1u);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(transport->cards().size(), cards_before);
}

// 场景:回合进行中发来技能命令,或者当前回合不接受插话。
// 期望:照旧排在回合之后(send_input),不插话。
TEST_F(RichRouter, SkillCommandsAndRefusedSteersStillQueue) {
    send("先查一下日志", "m1");
    sessions.set_active_turn(bound(), "turn-7");
    send("/review 这个提交", "m2");
    sessions.steer_status = TurnSteerStatus::NonSteerable;
    send("顺便看看磁盘", "m3");
    std::lock_guard<std::mutex> lock(sessions.mu);
    EXPECT_EQ(sessions.inputs.size(), 3u);
    ASSERT_EQ(sessions.steers.size(), 1u);  // 只有被拒绝的那次尝试
}

} // namespace
} // namespace acecode::channels::core

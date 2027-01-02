#ifdef ACECODE_ENABLE_MOBILE_REMOTE
// 手机的输入框:模型与思考深度、斜杠命令与技能、@ 文件与会话、蜂群、专家、目标、上下文用量。
// 这些都走网页用的同一批接口,这里验证手机拿到的选项、改动真的作用到会话上,以及授权范围之外的一律拿不到。
#include "agent/agent_loop.hpp"
#include "config/account_models.hpp"
#include "session/session_manager.hpp"
#include "session/session_serializer.hpp"
#include "session/turn_timing.hpp"
#include "session_host/follow_up_prompt_service.hpp"
#include "test_support/daemon/mobile_local_host.hpp"
#include "utils/cwd_hash.hpp"
#include <fstream>

namespace acecode::daemon {
namespace {
class MobileComposer : public MobileLocalHost {
protected:
    // 两个模型都指向本机一个没人监听的端口:用例只看配置与会话状态,不需要模型真的回答。
    void configure(SessionRegistryDeps& deps) override {
        ModelProfile plain;
        plain.name = "plain"; plain.provider = "openai"; plain.model = "plain-1";
        plain.base_url = "http://127.0.0.1:9/private-address"; plain.api_key = "sk-never-leaves";
        plain.context_window = 100000;
        auto deep = plain;
        deep.name = "deep"; deep.model = "deep-1";
        ModelReasoningOptions reasoning;
        reasoning.supported = true; reasoning.default_enabled = true;
        reasoning.supported_efforts = {"low", "medium", "high"}; reasoning.default_effort = "medium";
        deep.reasoning = reasoning;
        config.saved_models = {plain, deep};
        config.default_model_name = "plain";
        std::ofstream(home.root() / "config.json") << Json{{"default_model_name", "plain"}, {"saved_models", Json::array({
            Json{{"name", "plain"}, {"provider", "openai"}, {"model", "plain-1"}, {"base_url", plain.base_url}, {"api_key", plain.api_key}, {"context_window", 100000}},
            Json{{"name", "deep"}, {"provider", "openai"}, {"model", "deep-1"}, {"base_url", plain.base_url}, {"api_key", plain.api_key}, {"context_window", 100000},
                 {"reasoning", model_reasoning_options_to_json(reasoning)}}})}}.dump();
        deps.config = &config;
        deps.expert_registry = &experts;
        ExpertDraft draft;
        draft.id = "reviewer"; draft.display_name = "代码审查"; draft.profession = "找出改动里的问题";
        draft.description = "审查代码"; draft.quick_prompts = {"看看这次改动"};
        draft.lead = {"lead", "审查员", "审查", "认真审查代码。"};
        std::string error;
        ASSERT_TRUE(experts.create_global(draft, &error)) << error;
        const auto skill = std::filesystem::path(project) / ".agent" / "skills" / "weekly";
        std::filesystem::create_directories(skill);
        std::ofstream(skill / "SKILL.md") << "---\nname: weekly\ndescription: 写周报\n---\nbody\n";
        std::filesystem::create_directories(std::filesystem::path(project) / "src" / "main");
        for (const auto* name : {"src/main.cpp", "src/util.cpp", "README.md"})
            std::ofstream(std::filesystem::path(project) / name) << "x\n";
    }
    std::string workspace = digest(project).substr(0, 32);
    Json open(SessionBridge& bridge, const std::string& id) {
        store(project, id);
        ask(bridge, {{"type", "list"}});
        return ask(bridge, target({{"type", "watch"}}, id));
    }
    Json target(Json request, const std::string& id) const {
        request.update({{"watch", "w"}, {"workspace", workspace}, {"session", id}});
        return request;
    }
    static Json controls(SessionBridge& bridge, const std::function<bool(const Json&)>& wanted) {
        return wait(bridge, [&](const Json& frame) { return text(frame, "type") == "controls" && wanted(frame); });
    }
};

// 触发场景:手机打开输入框,取这个项目能选的东西。
// 期望行为:模型只有名字与思考深度,地址和密钥一个字都不出现;命令、项目技能、专家都在;
// 默认模型就是电脑上新会话会用的那个。
TEST_F(MobileComposer, OffersWhatTheDesktopComposerOffers) {
    SessionBridge bridge(services(), everything());
    const auto options = ask(bridge, {{"type", "options"}, {"workspace", workspace}});
    ASSERT_EQ(text(options, "type"), "options") << options.dump();
    EXPECT_EQ(text(options, "model"), "plain");
    ASSERT_EQ(options.at("models").size(), 2u);
    EXPECT_TRUE(options.at("models").at(0).at("reasoning").empty());
    EXPECT_EQ(options.at("models").at(1).at("reasoning").at("levels"), Json::array({"low", "medium", "high"}));
    EXPECT_EQ(text(options.at("models").at(1).at("reasoning"), "standard"), "medium");
    std::map<std::string, std::string> groups;
    for (const auto& row : options.at("commands")) groups[text(row, "name")] = text(row, "group");
    EXPECT_EQ(groups["goal"], "builtin");
    EXPECT_EQ(groups["compact"], "builtin");
    EXPECT_EQ(groups["weekly"], "project");
    ASSERT_EQ(options.at("experts").size(), 1u);
    EXPECT_EQ(text(options.at("experts").at(0), "name"), "代码审查");
    EXPECT_EQ(options.dump().find("sk-never-leaves"), std::string::npos);
    EXPECT_EQ(options.dump().find("private-address"), std::string::npos);
}

// 触发场景:没有界面的电脑,config.json 里一个模型也没有,只登录了 ACECode 账号。
// 期望行为:手机拿到账号的模型并标明来自账号,新会话默认用第一个;不带地址。
// 回归:只有桌面版托管的后台才给出账号模型,扫码连上后手机提示「这台电脑还没有模型」。
TEST_F(MobileComposer, OffersTheModelsOfTheAccountWithoutTheDesktop) {
    std::ofstream(home.root() / "config.json") << Json{{"saved_models", Json::array()}}.dump();
    auto catalog = std::make_shared<DesktopCatalog>();
    for (const auto* model : {"aurora", "gpt-6-luna"}) {
        ModelProfile entry;
        entry.name = account_model_name(8, model); entry.provider = "openai"; entry.model = model;
        entry.base_url = DesktopCatalog::endpoint;
        catalog->profiles.push_back(entry);
    }
    config.saved_models.clear();
    config.default_model_name.clear();
    config.desktop_catalog = catalog;
    SessionBridge bridge(services(), everything());
    const auto options = ask(bridge, {{"type", "options"}, {"workspace", workspace}});
    ASSERT_EQ(options.at("models").size(), 2u) << options.dump();
    EXPECT_EQ(text(options.at("models").at(0), "name"), "(acecode:8) aurora");
    EXPECT_TRUE(flag(options.at("models").at(0), "account"));
    EXPECT_EQ(text(options, "model"), "(acecode:8) aurora");
    EXPECT_EQ(options.dump().find("acecode.cc"), std::string::npos);
}

// 触发场景:在手机上给打开着的会话换模型、调思考深度、绑定和取消专家。
// 期望行为:电脑上的会话真的变了,新状态推回手机;不存在的模型、专家和深度被拒绝,原来的选择不动。
TEST_F(MobileComposer, ModelDepthAndExpertFollowThePhone) {
    SessionBridge bridge(services(), everything());
    ASSERT_EQ(text(open(bridge, "s1"), "type"), "snapshot");
    const auto change = [&](const Json& value) { return bridge.handle(target(Json{{"type", "configure"}}, "s1").patch(
        Json::array({{{"op", "add"}, {"path", "/" + value.begin().key()}, {"value", value.begin().value()}}}))); };
    EXPECT_TRUE(change({{"model", "deep"}}).empty());
    auto shown = controls(bridge, [](const Json& frame) { return text(frame.at("model"), "name") == "deep"; });
    EXPECT_EQ(text(shown.at("reasoning"), "chosen"), "");
    EXPECT_EQ(registry->current_model_state("s1")->name, "deep");
    EXPECT_TRUE(change({{"reasoning", "high"}}).empty());
    controls(bridge, [](const Json& frame) { return text(frame.at("reasoning"), "chosen") == "high"; });
    EXPECT_EQ(registry->current_model_state("s1")->reasoning_effort, std::optional<std::string>("high"));
    for (const auto& bad : {Json{{"model", "missing"}}, Json{{"reasoning", "extreme"}}, Json{{"expert", "missing"}}}) {
        const auto refused = change(bad);
        ASSERT_EQ(refused.size(), 1u) << bad.dump();
        EXPECT_EQ(text(refused.at(0), "error"), "setting") << bad.dump();
    }
    EXPECT_EQ(registry->current_model_state("s1")->name, "deep");
    EXPECT_TRUE(change({{"reasoning", ""}}).empty());
    controls(bridge, [](const Json& frame) { return text(frame.at("reasoning"), "chosen").empty(); });
    EXPECT_TRUE(change({{"expert", "reviewer"}}).empty());
    controls(bridge, [](const Json& frame) { return text(frame.at("expert"), "name") == "代码审查"; });
    EXPECT_TRUE(change({{"expert", ""}}).empty());
    controls(bridge, [](const Json& frame) { return text(frame.at("expert"), "id").empty(); });
}

// 触发场景:手机新建会话时选好了模型、深度、专家和蜂群。
// 期望行为:会话一建出来就是这些设置,不是先用默认的再改;选了不存在的专家时不建会话并说明原因。
TEST_F(MobileComposer, NewSessionStartsWithEveryChoice) {
    SessionBridge bridge(services(), everything());
    const auto create = [&](const std::string& expert) {
        return ask(bridge, {{"type", "create"}, {"operation", randomId()}, {"workspace", workspace}, {"text", "开始"},
                            {"model", "deep"}, {"reasoning", "low"}, {"expert", expert}, {"swarm", "star"}});
    };
    EXPECT_EQ(text(create("missing"), "error"), "setting");
    EXPECT_TRUE(registry->list_active().empty());
    const auto created = create("reviewer");
    ASSERT_EQ(text(created, "state"), "committed") << created.dump();
    const auto rows = registry->list_active();
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows.front().model_name, "deep");
    EXPECT_EQ(rows.front().expert_id, "reviewer");
    EXPECT_EQ(rows.front().swarm_mode, "star");
    EXPECT_EQ(registry->current_model_state(rows.front().id)->reasoning_effort, std::optional<std::string>("low"));
}

// 触发场景:在手机上用「目标」开一个目标,再暂停、清除;又发一条不认识的 / 开头的话。
// 期望行为:目标的内容与状态推回手机,对话里有说明;命令立即算完成,不会一直显示提交中;
// 不是命令的照常当消息发给模型,带附件或引用的命令被拒绝。
TEST_F(MobileComposer, GoalRunsAsACommandAndCanBePaused) {
    SessionBridge bridge(services(), everything());
    open(bridge, "s1");
    const auto send = [&](const std::string& content, Json extra = Json::object()) {
        extra.update({{"type", "send"}, {"operation", randomId()}, {"text", content}});
        return ask(bridge, target(extra, "s1"));
    };
    EXPECT_EQ(text(send("/goal 整理文档", {{"references", Json::array({Json{{"session_id", "x"}}})}}), "error"), "plain_command");
    EXPECT_EQ(text(send("/goal 整理文档"), "state"), "committed");
    std::string told;
    const auto shown = wait(bridge, [&](const Json& frame) {
        if (frame.contains("item") && text(frame.at("item"), "kind") == "status") told += text(frame.at("item"), "text") + "\n";
        return text(frame, "type") == "controls" && frame.at("goal").is_object();
    });
    EXPECT_EQ(text(shown.at("goal"), "objective"), "整理文档");
    EXPECT_EQ(text(shown.at("goal"), "status"), "active");
    EXPECT_NE(told.find("目标开始：整理文档"), std::string::npos) << told;
    EXPECT_TRUE(bridge.handle(target({{"type", "configure"}, {"goal", "pause"}}, "s1")).empty());
    controls(bridge, [](const Json& frame) { return frame.at("goal").is_object() && text(frame.at("goal"), "status") == "paused"; });
    EXPECT_TRUE(bridge.handle(target({{"type", "configure"}, {"goal", "clear"}}, "s1")).empty());
    controls(bridge, [](const Json& frame) { return frame.at("goal").is_null(); });
    EXPECT_EQ(text(bridge.handle(target({{"type", "configure"}, {"goal", "delete everything"}}, "s1")).at(0), "type"), "error");
}

// 触发场景:一轮正常结束,手机已经打开这个会话,电脑过一会儿才写好预测的下一句;之后重新打开、
// 关掉「显示预测消息」再打开、打开开关后发下一条。
// 期望行为:预测写好后自己推到手机,不用重新打开;重新打开时第一帧就带着;关掉后一个字都不给;
// 新的一轮开始就收回,手机不会拿着上一轮的预测。
TEST_F(MobileComposer, SuggestionArrivesAfterTheTurnAndLeavesWithTheNext) {
    ChatMessage asked, answered;
    asked.role = "user"; asked.uuid = "u1"; asked.content = "写解析器";
    answered.role = "assistant"; answered.content = "写好了,还没有测试。";
    {
        std::filesystem::create_directories(SessionStorage::get_project_dir(project));
        std::ofstream out(path_from_utf8(SessionStorage::session_path(SessionStorage::get_project_dir(project), "s1")));
        for (const auto& message : {asked, answered, make_turn_timing_message({"u1", 100, 200, 100, "completed"}, "")})
            out << serialize_message(message) << "\n";
    }
    SessionBridge bridge(services(), everything());
    ASSERT_EQ(text(open(bridge, "s1"), "type"), "snapshot");
    const auto first = [&] { return text(controls(bridge, [](const Json&) { return true; }), "suggestion"); };
    const auto reopen = [&] { ask(bridge, target({{"type", "watch"}}, "s1")); return first(); };
    EXPECT_EQ(first(), "");
    ASSERT_TRUE(FollowUpPromptStore(follow_up_prompt_store_path()).save("s1", "u1:200", "跑一遍解析器的测试", 1));
    controls(bridge, [](const Json& frame) { return text(frame, "suggestion") == "跑一遍解析器的测试"; });
    EXPECT_EQ(reopen(), "跑一遍解析器的测试");
    config.web_ui.follow_up_prompts = false;
    EXPECT_EQ(reopen(), "");
    config.web_ui.follow_up_prompts = true;
    EXPECT_EQ(reopen(), "跑一遍解析器的测试");
    ask(bridge, target({{"type", "send"}, {"operation", randomId()}, {"text", "先不用"}}, "s1"));
    controls(bridge, [](const Json& frame) { return text(frame, "suggestion").empty(); });
}

// 触发场景:在手机上用技能开一个会话,并引用另一个会话。
// 期望行为:模型收到的是展开后的技能提示和被引用会话的内容,手机与电脑上显示的仍是用户打的那句话。
TEST_F(MobileComposer, SkillsAndSessionReferencesExpandLikeOnTheDesktop) {
    store(other, "notes", [](SessionMeta& meta) { meta.title = "旧方案"; });
    std::ofstream(std::filesystem::path(SessionStorage::get_project_dir(other)) / "notes.jsonl")
        << Json{{"role", "user"}, {"content", "之前定的方案"}, {"uuid", "u1"}, {"timestamp", "2026-01-01T00:00:00Z"}}.dump() << "\n";
    SessionBridge bridge(services(), everything());
    const auto message = [&](const Json& created) {
        EXPECT_EQ(text(created, "state"), "committed") << created.dump();
        const auto entry = registry->acquire(text(created, "created"));
        for (int i = 0; entry && i < 500; ++i) {
            for (const auto& item : entry->sm->load_active_messages())
                if (!text(item.metadata, "client_message_id").empty()) return item;
            std::this_thread::sleep_for(10ms);
        }
        return ChatMessage{};
    };
    const auto skill = message(ask(bridge, {{"type", "create"}, {"operation", randomId()}, {"workspace", workspace},
                                            {"text", "/weekly 写本周的"}}));
    EXPECT_NE(skill.content, "/weekly 写本周的");
    EXPECT_NE(skill.content.find("weekly"), std::string::npos);
    EXPECT_EQ(text(skill.metadata, "display_text"), "/weekly 写本周的");
    Json reference, found;
    for (int i = 0; i < 100 && reference.is_null(); ++i) {
        found = ask(bridge, {{"type", "mention"}, {"id", "1"}, {"workspace", workspace}, {"query", ""}});
        for (const auto& row : found.at("sessions"))
            if (text(row, "session_id") == "notes") reference = row;
        std::this_thread::sleep_for(50ms);
    }
    ASSERT_EQ(text(reference, "title"), "旧方案") << found.dump();
    const auto quoted = message(ask(bridge, {{"type", "create"}, {"operation", randomId()}, {"workspace", workspace},
                                             {"text", "照着 @旧方案 继续"}, {"references", Json::array({reference})}}));
    EXPECT_NE(quoted.content.find("之前定的方案"), std::string::npos) << quoted.content;
    EXPECT_EQ(text(quoted.metadata, "display_text"), "照着 @旧方案 继续");
}

// 触发场景:手机输入 @ 找文件,一层一层往下敲;还试了跳出项目的写法。
// 期望行为:列的是正在敲的那一层,文件夹在前、按名字筛选;跳出项目的写法什么都找不到;
// 只授权了一个项目的手机看不到别的会话,也不能引用。
TEST_F(MobileComposer, MentionStaysInsideTheProject) {
    store(other, "secret");
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const auto files = [&](const std::string& query) {
        std::vector<std::string> names;
        const auto reply = ask(bridge, {{"type", "mention"}, {"id", "1"}, {"workspace", workspace}, {"query", query}});
        for (const auto& row : reply.at("files"))
            names.push_back(text(row, "path") + (flag(row, "folder") ? "/" : ""));
        return names;
    };
    EXPECT_EQ(files("src/ma"), (std::vector<std::string>{"src/main/", "src/main.cpp"}));
    EXPECT_EQ(files("read"), (std::vector<std::string>{"README.md"}));
    for (const auto& outside : {"../", "../other/", "/etc/", "src/../../", "C:/"}) EXPECT_TRUE(files(outside).empty()) << outside;
    SessionBridge narrow(services(), only(project));
    ask(narrow, {{"type", "list"}});
    for (int i = 0; i < 20; ++i) {
        const auto reply = ask(narrow, {{"type", "mention"}, {"id", "1"}, {"workspace", workspace}, {"query", ""}});
        ASSERT_TRUE(reply.at("sessions").empty()) << reply.dump();
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_EQ(text(ask(narrow, {{"type", "create"}, {"operation", randomId()}, {"workspace", workspace}, {"text", "x"},
                                {"references", Json::array({Json{{"session_id", "secret"}, {"workspace_hash", compute_cwd_hash(other)}}})}}),
                   "error"), "denied");
}

// 触发场景:公网中继那种窄授权的手机也发来这些请求。
// 期望行为:选项、查找、改设置都拿不到;它发 /sandbox off 只当一句普通的话,不会真的关掉沙盒。
TEST_F(MobileComposer, NarrowRelayGrantGetsNoneOfIt) {
    store(project, "s1");
    Database relay(data, Database::Scope::Relay);
    SessionBridge bridge({*registry, *client, *server, relay, jobs}, only(project));
    ask(bridge, {{"type", "list"}});
    EXPECT_EQ(text(ask(bridge, {{"type", "options"}, {"workspace", workspace}}), "error"), "denied");
    EXPECT_EQ(text(ask(bridge, {{"type", "mention"}, {"id", "1"}, {"workspace", workspace}, {"query", ""}}), "error"), "denied");
    ask(bridge, target({{"type", "watch"}}, "s1"));
    EXPECT_EQ(text(ask(bridge, target({{"type", "configure"}, {"model", "deep"}}, "s1")), "type"), "error");
    EXPECT_EQ(text(ask(bridge, target({{"type", "send"}, {"operation", randomId()}, {"text", "/sandbox off"}}, "s1")), "state"), "accepted");
    const auto entry = registry->acquire("s1");
    ASSERT_TRUE(entry);
    std::string content;
    for (int i = 0; i < 500 && content.empty(); ++i) {
        for (const auto& item : entry->sm->load_active_messages())
            if (!text(item.metadata, "client_message_id").empty()) content = item.content;
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_EQ(content, "/sandbox off");
}
} // namespace
} // namespace acecode::daemon
#endif

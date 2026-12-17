#include <gtest/gtest.h>

#include "loop/loop_request.hpp"
#include "loop/scheduled_task_tool.hpp"
#include "config/config.hpp"
#include "utils/uuid.hpp"
#include "workspace/workspace_registry.hpp"

#include <filesystem>
#include <map>
#include <set>

namespace {
using namespace acecode;
using namespace acecode::loop;
using nlohmann::json;

class ScheduledTaskToolTest : public testing::Test {
protected:
    std::filesystem::path root = std::filesystem::temp_directory_path() /
        ("acecode-scheduled-tool-" + generate_uuid());
    AppConfig config;
    std::shared_mutex config_mutex;
    desktop::WorkspaceRegistry workspaces;
    std::unique_ptr<LoopStore> store;
    std::shared_ptr<ScheduledTaskService> service;
    std::int64_t now = 1'800'000'000'000;

    void SetUp() override {
        std::filesystem::create_directories(root);
        store = std::make_unique<LoopStore>(root / "loops.sqlite3");
        ASSERT_TRUE(store->initialize());
        ModelProfile model;
        model.name = "test-model";
        config.saved_models.push_back(model);
        config.default_model_name = model.name;
        service = std::make_shared<ScheduledTaskService>(
            *store, config, config_mutex, workspaces, (root / "projects").string(),
            nullptr, [this] { return now; });
    }

    void TearDown() override {
        service.reset();
        store.reset();
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    json arguments() const {
        return {{"name", "Meeting"}, {"prompt", "Remind me about the meeting"},
                {"schedule", {{"kind", "once"}, {"once_at_ms", now + 60'000}}}};
    }

    json response(const std::string& mode) const {
        return {{"answers", json::array({{
            {"question_id", "scheduled-task-permission"}, {"selected", json::array({mode})}}})}};
    }

    ToolContext context(const std::string& mode = "yolo") {
        ToolContext ctx;
        ctx.ask_user_questions = [this, mode](const json& questions) {
            EXPECT_TRUE(store->list_loops().empty());
            EXPECT_EQ(questions[0]["options"][0]["value"], "yolo");
            EXPECT_TRUE(questions[0]["options"][0]["recommended"].get<bool>());
            return response(mode);
        };
        return ctx;
    }

    // 直接写库,等同页面“手动添加”:不经过 AI 创建路径的提示词检查和模型校验。
    // 时区故意用 +05:45,和 daemon 所在时区对不上,用来确认修改时沿用任务自己的时区。
    LoopDefinition seed(const std::string& prompt = "Summarize yesterday",
                        const std::string& model = "test-model") {
        LoopDefinition task;
        task.name = "Daily report";
        task.prompt = prompt;
        task.model_name = model;
        task.permission_mode = "yolo";
        task.schedule.kind = ScheduleKind::Once;
        task.schedule.once_at_ms = now + 60'000;
        task.schedule.timezone_offset_minutes = 345;
        StoreError error;
        const auto created = store->create_loop(task, now, &error);
        EXPECT_TRUE(created) << error.message;
        return created.value_or(task);
    }

    // 不该提问的路径用它:一旦弹出提问就判失败。
    static ToolContext never_asks() {
        ToolContext ctx;
        ctx.ask_user_questions = [](const json& questions) {
            ADD_FAILURE() << "这条路径不应向用户提问: " << questions.dump();
            return json::object();
        };
        return ctx;
    }

    // 按题目 id 作答(没给答案的题目不答),并记下收到的题目。
    static ToolContext answering(std::map<std::string, std::string> choices,
                                 std::vector<json>* asked = nullptr) {
        ToolContext ctx;
        ctx.ask_user_questions = [choices, asked](const json& questions) {
            json answers = json::array();
            for (const auto& question : questions) {
                if (asked) asked->push_back(question);
                const auto choice = choices.find(question.value("id", ""));
                if (choice == choices.end()) continue;
                answers.push_back({{"question_id", choice->first},
                                   {"selected", json::array({choice->second})}});
            }
            return json{{"answers", answers}};
        };
        return ctx;
    }

    // 用户没有真正作答的几种回复:取消、插话、超时、策略自动采纳。
    static std::vector<json> unanswered_replies(const std::string& question_id, const std::string& value) {
        json automatic = {{"answers", json::array({{{"question_id", question_id},
            {"selected", json::array({value})}, {"auto_selected", true}}})}};
        return {{{"cancelled", true}}, {{"interjected", true}}, {{"timed_out", true}},
                json::object(), automatic};
    }
};

TEST_F(ScheduledTaskToolTest, UserSelectionOverridesModelArgumentsAndPersistsExistingDefinition) {
    auto args = arguments();
    args["permission_mode"] = "yolo";
    const auto result = create_scheduled_task_tool(service).execute(args.dump(), context("default"));
    ASSERT_TRUE(result.success) << result.output;
    const auto data = json::parse(result.output);
    ASSERT_TRUE(data["created"].get<bool>());
    const auto saved = store->get_loop(data["task"]["id"]);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->permission_mode, "default");
    EXPECT_EQ(saved->model_name, "test-model");
    EXPECT_EQ(saved->next_run_at_ms, now + 60'000);
    EXPECT_FALSE(saved->use_worktree);
    EXPECT_TRUE(saved->workspace_cwd.empty());
    EXPECT_TRUE(store->list_runs(saved->id).empty());
}

TEST_F(ScheduledTaskToolTest, CancellationInterjectionTimeoutAndMissingAnswersNeverCreate) {
    auto tool = create_scheduled_task_tool(service);
    auto ctx = context();
    std::vector<json> replies = {{{"cancelled", true}}, {{"interjected", true}},
        {{"timed_out", true}}, json::object(), response("unknown")};
    auto automatic = response("yolo");
    automatic["answers"][0]["auto_selected"] = true;
    replies.push_back(automatic);
    for (const auto& reply : replies) {
        ctx.ask_user_questions = [reply](const json&) { return reply; };
        EXPECT_FALSE(tool.execute(arguments().dump(), ctx).success) << reply;
        EXPECT_TRUE(store->list_loops().empty());
    }
    EXPECT_FALSE(tool.execute(arguments().dump(), {}).success);
}

TEST_F(ScheduledTaskToolTest, ValidatesBeforeAskingAndRechecksAfterUserAnswers) {
    auto args = arguments();
    args["model_name"] = "missing";
    int questions = 0;
    auto ctx = context();
    ctx.ask_user_questions = [this, &questions](const json&) {
        ++questions;
        config.saved_models.clear();
        return response("yolo");
    };
    auto tool = create_scheduled_task_tool(service);
    EXPECT_FALSE(tool.execute(args.dump(), ctx).success);
    EXPECT_EQ(questions, 0);
    EXPECT_FALSE(tool.execute(arguments().dump(), ctx).success);
    EXPECT_EQ(questions, 1);
    EXPECT_TRUE(store->list_loops().empty());
}

// 触发场景:用户只用桌面版账号登录,本地没有保存任何模型,也没有默认模型;账号模型随页面
// 同步发布进 desktop_catalog。
// 期望:AI 建任务时指定账号模型能建成;不指定模型时取账号模型里的第一个。
// 回归:以前只认本地保存的模型,账号模型一律 INVALID_MODEL,只用账号登录的用户建不了任务。
TEST_F(ScheduledTaskToolTest, AccountModelsCanBeChosenAndDefaultWhenNothingIsSaved) {
    ModelProfile aurora;
    aurora.name = "(acecode:42) aurora";
    aurora.model = "aurora";
    ModelProfile luna;
    luna.name = "(acecode:42) gpt-6-luna";
    luna.model = "gpt-6-luna";
    auto catalog = std::make_shared<DesktopCatalog>();
    catalog->profiles = {aurora, luna};
    {
        std::unique_lock<std::shared_mutex> lock(config_mutex);
        config.saved_models.clear();
        config.default_model_name.clear();
        config.desktop_catalog = catalog;
    }
    auto tool = create_scheduled_task_tool(service);
    auto chosen = arguments();
    chosen["model_name"] = luna.name;
    auto result = tool.execute(chosen.dump(), answering({{"scheduled-task-permission", "yolo"}}));
    EXPECT_TRUE(result.success) << result.output;
    result = tool.execute(arguments().dump(), answering({{"scheduled-task-permission", "yolo"}}));
    EXPECT_TRUE(result.success) << result.output;

    std::set<std::string> models;
    for (const auto& loop : store->list_loops()) models.insert(loop.model_name);
    EXPECT_EQ(models, (std::set<std::string>{aurora.name, luna.name}));
}

// 场景:同一工作区已经有一个同样时间的任务(页面手动建的),再让 AI 用工具建一个。
// 期望:照样创建成功(同一工作区的任务可以同时运行);工作区目录对不上仍按手动创建的
// 校验返回 INVALID_WORKSPACE。
// 回归:以前工具返回 SCHEDULE_CONFLICT,AI 只能让用户改时间。
TEST_F(ScheduledTaskToolTest, SameTimeInSameWorkspaceCreatesAndValidationMatchesManualCreation) {
    const auto workspace = workspaces.register_new((root / "projects").string(), root.string());
    auto args = arguments();
    args["workspace_hash"] = workspace.hash;
    args["workspace_cwd"] = workspace.cwd;
    args["model_name"] = "test-model";
    LoopDefinition manual;
    ValidationError error;
    ASSERT_TRUE(parse_loop_request(args, now, {"test-model"},
        [&workspace](const std::string&) { return std::optional<std::string>(workspace.cwd); }, manual, error));
    ASSERT_TRUE(store->create_loop(manual, now));
    auto ctx = context();
    ctx.ask_user_questions = [this](const json&) { return response("yolo"); };
    auto tool = create_scheduled_task_tool(service);
    const auto result = tool.execute(args.dump(), ctx);
    EXPECT_TRUE(result.success) << result.output;
    EXPECT_EQ(store->list_loops().size(), 2u);
    args["workspace_cwd"] = "wrong-directory";
    EXPECT_EQ(json::parse(tool.execute(args.dump(), ctx).output)["error"], "INVALID_WORKSPACE");
}

TEST_F(ScheduledTaskToolTest, ExpiredTimeAbortAndServiceShutdownDoNotCreate) {
    auto tool = create_scheduled_task_tool(service);
    auto args = arguments();
    args["schedule"]["once_at_ms"] = now - 1;
    EXPECT_FALSE(tool.execute(args.dump(), context()).success);
    std::atomic<bool> abort{true};
    auto ctx = context();
    ctx.abort_flag = &abort;
    EXPECT_FALSE(tool.execute(arguments().dump(), ctx).success);
    abort.store(false);
    ctx.ask_user_questions = [this](const json&) {
        auto reply = response("yolo");
        service.reset();
        return reply;
    };
    EXPECT_FALSE(tool.execute(arguments().dump(), ctx).success);
    EXPECT_TRUE(store->list_loops().empty());
}

TEST_F(ScheduledTaskToolTest, IntervalDefaultAndInclusiveDateRangeUseExistingSchedule) {
    auto args = arguments();
    args["schedule"] = {{"kind", "interval"}, {"interval_value", 1}, {"interval_unit", "days"},
                        {"valid_from_ms", now + kLoopDayMs}, {"valid_until_ms", now + 3 * kLoopDayMs}};
    const auto result = create_scheduled_task_tool(service).execute(args.dump(), context());
    ASSERT_TRUE(result.success) << result.output;
    const auto saved = store->list_loops().front();
    EXPECT_EQ(saved.schedule.anchor_ms, now);
    auto occurrence = saved.next_run_at_ms;
    for (int day = 1; day <= 3; ++day) {
        ASSERT_TRUE(occurrence);
        EXPECT_EQ(*occurrence, now + day * kLoopDayMs);
        occurrence = next_occurrence_ms(saved.schedule, *occurrence);
    }
    EXPECT_FALSE(occurrence);
}

// 触发场景:用户说「建立定时任务，每天帮我生成代码」,模型把原话整句写进 prompt。
// bug 表现:到点执行时会话把「建立定时任务」当成新请求,又建出一个子定时任务。
// 期望:AI 创建路径在弹权限提问之前就拒绝(错误码 PROMPT_CONTAINS_CREATION_REQUEST,
// 提示改写为单次要做的事),不弹窗、不落库。
TEST_F(ScheduledTaskToolTest, PromptCarryingCreationRequestIsRejectedBeforeAsking) {
    int questions = 0;
    auto ctx = context();
    ctx.ask_user_questions = [this, &questions](const json&) {
        ++questions;
        return response("yolo");
    };
    auto tool = create_scheduled_task_tool(service);
    for (const char* prompt : {"建立定时任务，每天帮我生成代码",
                               "/scheduled-task 每天提醒我喝水",
                               "Create a scheduled task that backs up the repo"}) {
        auto args = arguments();
        args["prompt"] = prompt;
        const auto result = tool.execute(args.dump(), ctx);
        ASSERT_FALSE(result.success) << prompt;
        const auto data = json::parse(result.output);
        EXPECT_EQ(data["error"], "PROMPT_CONTAINS_CREATION_REQUEST") << prompt;
        EXPECT_NE(data["message"].get<std::string>().find("只写单次要做的事"), std::string::npos);
    }
    EXPECT_EQ(questions, 0);
    EXPECT_TRUE(store->list_loops().empty());

    // 改写成单次执行内容后照常走权限提问并创建。
    auto args = arguments();
    args["prompt"] = "生成代码：每天的数据导出脚本";
    ASSERT_TRUE(tool.execute(args.dump(), ctx).success);
    EXPECT_EQ(questions, 1);
    EXPECT_EQ(store->list_loops().size(), 1u);
}

// 触发场景:判定「prompt 是否仍带着创建定时任务的请求」。
// 期望:动词(+量词)紧挨「定时任务」等名词、斜杠技能标记、英文 create a scheduled
// task 一律命中;提到定时任务但不是要新建的监控 / 汇报 / 提醒类内容不能误伤 ——
// 例如「检查昨天新增的定时任务」中间隔着「的」,「假设定时任务失败」没有建任务的动词。
// 场景:AI 创建定时任务时模型要能设置旧通知清理(“只保留最近 5 次，旧的自动归档”)。
// 期望:工具 schema 暴露三个参数(保留个数 1..100);传入后写进任务;两个开关
// 同时为 true 时在弹权限提问之前就被拒绝,任务不落库。
TEST_F(ScheduledTaskToolTest, SessionCleanupArgumentsAreDeclaredAndPersisted) {
    const auto tool = create_scheduled_task_tool(service);
    const auto& properties = tool.definition.parameters["properties"];
    ASSERT_TRUE(properties.contains("auto_archive_old_sessions"));
    ASSERT_TRUE(properties.contains("auto_delete_old_sessions"));
    ASSERT_TRUE(properties.contains("keep_recent_sessions"));
    EXPECT_EQ(properties["keep_recent_sessions"]["minimum"], 1);
    EXPECT_EQ(properties["keep_recent_sessions"]["maximum"], 100);

    auto args = arguments();
    args["auto_archive_old_sessions"] = true;
    args["keep_recent_sessions"] = 5;
    auto ctx = context();
    const auto result = tool.execute(args.dump(), ctx);
    ASSERT_TRUE(result.success) << result.output;
    const auto loops = store->list_loops();
    ASSERT_EQ(loops.size(), 1u);
    EXPECT_TRUE(loops[0].auto_archive_old_sessions);
    EXPECT_FALSE(loops[0].auto_delete_old_sessions);
    EXPECT_EQ(loops[0].keep_recent_sessions, 5);

    auto conflicting = arguments();
    conflicting["auto_archive_old_sessions"] = true;
    conflicting["auto_delete_old_sessions"] = true;
    ToolContext never_asks;
    never_asks.ask_user_questions = [](const json&) {
        ADD_FAILURE() << "互斥参数应在提问前被拒绝";
        return json::object();
    };
    const auto rejected = tool.execute(conflicting.dump(), never_asks);
    EXPECT_FALSE(rejected.success);
    EXPECT_NE(rejected.output.find("CONFLICTING_SESSION_CLEANUP"), std::string::npos);
    EXPECT_EQ(store->list_loops().size(), 1u);
}

TEST(ScheduledTaskPromptCheck, FlagsCreationRequestsButKeepsOrdinaryTaskText) {
    for (const char* prompt : {"建立定时任务，每天帮我生成代码", "帮我设置一个定时任务",
                               "请 创建 定时提醒：早上9点起床", "新建一条计划任务",
                               "加个定时任务提醒我开会", "$scheduled-task 每周汇总",
                               "call create_scheduled_task again", "Set up a cron job for backups",
                               "Schedule another scheduled task"}) {
        EXPECT_TRUE(prompt_requests_scheduled_task_creation(prompt)) << prompt;
    }
    for (const char* prompt : {"生成代码：每天的数据导出脚本", "提醒用户：参加会议",
                               "检查昨天新增的定时任务运行情况并汇报", "假设定时任务失败就通知我",
                               "汇总定时任务页面上的失败记录", "Summarize the scheduled task runs",
                               "Remind me about the meeting"}) {
        EXPECT_FALSE(prompt_requests_scheduled_task_creation(prompt)) << prompt;
    }
}

// 触发场景:create_scheduled_task 是按技能延迟开放的工具。
// 期望:工具声明了技能索引用的触发说明(含中文触发词),并声明在定时任务执行
// 会话中隐藏(拒绝文案要求「只做一次底层工作、不再建任务」)。
TEST(ScheduledTaskPromptCheck, ToolDeclaresActivationHintAndLoopExecutionRefusal) {
    const auto tool = create_scheduled_task_tool({});
    EXPECT_EQ(tool.activation_skill, "scheduled-task");
    EXPECT_NE(tool.activation_hint.find("建立定时任务"), std::string::npos);
    EXPECT_NE(tool.loop_execution_refusal.find("do not schedule anything"), std::string::npos);
}

// 触发场景:用户在对话里问“有哪些定时任务”,或要改某个任务前先查它的 id。
// 期望:不带 id 列出全部任务,带上时间摘要、按任务时区写好的下次运行时间和最近一次
// 运行;超过 400 字节的提示词截短并标记 prompt_truncated(提示词上限 256 KiB,全量
// 列出会撑爆上下文)。带 id 时返回完整提示词和最近几次运行。查不到的 id 报 NOT_FOUND。
TEST_F(ScheduledTaskToolTest, ListShowsEveryTaskAndReadsOneInFull) {
    std::string long_prompt;
    for (int i = 0; i < 200; ++i) long_prompt += "汇总";
    const auto long_task = seed(long_prompt);
    const auto tool = list_scheduled_tasks_tool(service);
    EXPECT_TRUE(tool.is_read_only);

    const auto all = tool.execute("{}", never_asks());
    ASSERT_TRUE(all.success) << all.output;
    const auto listed = json::parse(all.output);
    ASSERT_EQ(listed["tasks"].size(), 1u);
    const auto& item = listed["tasks"][0];
    EXPECT_EQ(item["id"], long_task.id);
    EXPECT_EQ(item["schedule_summary"], "单次");
    // 任务时区是 +05:45,下次运行时间按它写,不按 daemon 所在时区。
    // now 是 2027-01-15 08:00:00 UTC,任务在一分钟后。
    EXPECT_EQ(item["next_run_local"], "2027-01-15 13:46 UTC+05:45");
    EXPECT_TRUE(item["latest_run"].is_null());
    EXPECT_TRUE(item["prompt_truncated"].get<bool>());
    EXPECT_LE(item["prompt"].get<std::string>().size(), 400u);
    EXPECT_EQ(listed["now_ms"], now);

    json args = {{"id", long_task.id}};
    const auto one = tool.execute(args.dump(), never_asks());
    ASSERT_TRUE(one.success) << one.output;
    const auto detail = json::parse(one.output);
    EXPECT_EQ(detail["task"]["prompt"], long_prompt);
    EXPECT_TRUE(detail["task"]["recent_runs"].is_array());
    ASSERT_TRUE(one.summary);
    EXPECT_EQ(one.summary->object, "Daily report");

    args["id"] = "no-such-task";
    const auto missing = tool.execute(args.dump(), never_asks());
    EXPECT_FALSE(missing.success);
    EXPECT_EQ(json::parse(missing.output)["error"], "NOT_FOUND");
}

// 触发场景:用户说“把每日报告改个名字、改到晚一点”,模型只传要改的字段,还顺手
// 夹带了 permission_mode。
// 期望:只改给出的字段,提示词 / 模型原样保留;改名和改时间不向用户提问;模型传的
// permission_mode 被忽略,任务仍是用户当初选的权限;没写时区的新时间沿用任务原来的
// 时区(不换成 daemon 所在时区);工具行摘要带回任务名。
TEST_F(ScheduledTaskToolTest, UpdateChangesOnlyGivenFieldsAndNeverThePermission) {
    auto task = seed();
    task.permission_mode = "default";
    ASSERT_TRUE(store->update_loop(task.id, task, now));
    const json args = {{"id", task.id}, {"name", "Evening report"}, {"permission_mode", "yolo"},
                       {"schedule", {{"kind", "once"}, {"once_at_ms", now + 120'000}}}};
    const auto result = update_scheduled_task_tool(service).execute(args.dump(), never_asks());
    ASSERT_TRUE(result.success) << result.output;
    const auto data = json::parse(result.output);
    EXPECT_TRUE(data["updated"].get<bool>());
    EXPECT_EQ(data["changed"], json::array({"名称", "执行时间"}));
    ASSERT_TRUE(result.summary);
    EXPECT_EQ(result.summary->object, "Evening report");
    EXPECT_EQ(result.metadata["scheduled_task"]["name"], "Evening report");

    const auto saved = store->get_loop(task.id);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->name, "Evening report");
    EXPECT_EQ(saved->prompt, "Summarize yesterday");
    EXPECT_EQ(saved->model_name, "test-model");
    EXPECT_EQ(saved->permission_mode, "default");
    EXPECT_EQ(saved->next_run_at_ms, now + 120'000);
    EXPECT_EQ(saved->schedule.timezone_offset_minutes, 345);
}

// 触发场景:任务是页面“手动添加”建的,提示词里本来就有“建立定时任务”字样,选的模型
// 后来也被删了;用户只想让 AI 改一下执行时间。
// bug 表现(整份重新校验时):只改时间也被 PROMPT_CONTAINS_CREATION_REQUEST 或
// INVALID_MODEL 拒绝,任务从此在对话里改不动。
// 期望:没动的提示词和模型按现值放行;这次真的把提示词改成带创建请求的内容,或换成
// 不存在的模型,仍然拒绝,且拒绝发生在提问之前。
TEST_F(ScheduledTaskToolTest, UntouchedLegacyPromptAndRemovedModelDoNotBlockOtherEdits) {
    const auto task = seed("建立定时任务，每天帮我生成代码", "removed-model");
    const auto tool = update_scheduled_task_tool(service);
    json args = {{"id", task.id}, {"schedule", {{"kind", "once"}, {"once_at_ms", now + 300'000}}}};
    const auto moved = tool.execute(args.dump(), never_asks());
    ASSERT_TRUE(moved.success) << moved.output;
    EXPECT_EQ(store->get_loop(task.id)->next_run_at_ms, now + 300'000);
    EXPECT_EQ(store->get_loop(task.id)->model_name, "removed-model");

    // 模型常把列表里的字段原样传回:值没变的提示词和模型同样不能卡住这次修改。
    args = {{"id", task.id}, {"prompt", task.prompt}, {"model_name", "removed-model"},
            {"schedule", {{"kind", "once"}, {"once_at_ms", now + 600'000}}}};
    const auto echoed = tool.execute(args.dump(), never_asks());
    ASSERT_TRUE(echoed.success) << echoed.output;
    EXPECT_EQ(json::parse(echoed.output)["changed"], json::array({"执行时间"}));
    EXPECT_EQ(store->get_loop(task.id)->next_run_at_ms, now + 600'000);

    args = {{"id", task.id}, {"prompt", "新建一个定时任务，每周汇总"}};
    const auto bad_prompt = tool.execute(args.dump(), never_asks());
    EXPECT_FALSE(bad_prompt.success);
    EXPECT_EQ(json::parse(bad_prompt.output)["error"], "PROMPT_CONTAINS_CREATION_REQUEST");

    args = {{"id", task.id}, {"model_name", "missing"}};
    const auto bad_model = tool.execute(args.dump(), never_asks());
    EXPECT_FALSE(bad_model.success);
    EXPECT_EQ(json::parse(bad_model.output)["error"], "INVALID_MODEL");
    EXPECT_EQ(store->get_loop(task.id)->prompt, task.prompt);
}

// 触发场景:AI 要改一个任务的提示词。这个任务当初由用户批准了完全访问权限,换提示词
// 等于换了一份无人值守执行的内容。
// 期望:保存前向用户确认,题目里有任务名,选项说明里列出改了什么;取消、插话、超时、
// 策略自动采纳、选“不修改”、没有提问通道,都不落库;只有用户本人选“保存修改”才保存。
TEST_F(ScheduledTaskToolTest, PromptChangeIsSavedOnlyAfterTheUserConfirms) {
    const auto task = seed();
    const auto tool = update_scheduled_task_tool(service);
    const json args = {{"id", task.id}, {"prompt", "Summarize today"}};

    auto replies = unanswered_replies("scheduled-task-update", "save");
    replies.push_back({{"answers", json::array({{{"question_id", "scheduled-task-update"},
                                                  {"selected", json::array({"keep"})}}})}});
    for (const auto& reply : replies) {
        ToolContext ctx;
        ctx.ask_user_questions = [reply](const json&) { return reply; };
        EXPECT_FALSE(tool.execute(args.dump(), ctx).success) << reply;
        EXPECT_EQ(store->get_loop(task.id)->prompt, "Summarize yesterday") << reply;
    }
    const auto no_channel = tool.execute(args.dump(), {});
    EXPECT_FALSE(no_channel.success);
    EXPECT_EQ(json::parse(no_channel.output)["error"], "CONFIRMATION_REQUIRED");
    // 绕过工具直接调保存、又没带“用户已确认”:同样不落库。
    EXPECT_FALSE(service->update(task.id, {{"prompt", "Summarize today"}}).success);
    EXPECT_EQ(store->get_loop(task.id)->prompt, "Summarize yesterday");

    std::vector<json> asked;
    const auto saved = tool.execute(args.dump(), answering({{"scheduled-task-update", "save"}}, &asked));
    ASSERT_TRUE(saved.success) << saved.output;
    ASSERT_EQ(asked.size(), 1u);
    EXPECT_NE(asked[0]["text"].get<std::string>().find("Daily report"), std::string::npos);
    EXPECT_NE(asked[0]["options"][0]["description"].get<std::string>().find("提示词"), std::string::npos);
    EXPECT_EQ(store->get_loop(task.id)->prompt, "Summarize today");
    EXPECT_EQ(store->get_loop(task.id)->permission_mode, "yolo");
}

// 触发场景:用户说“这个任务改成默认权限”。
// 期望:模型只能传 change_permission,由工具向用户出那道权限选择题;用户选了才改,
// 策略自动采纳的答案不算;同时要改提示词时两道题一次问完,各自都要有明确答案。
TEST_F(ScheduledTaskToolTest, PermissionChangesOnlyThroughTheUsersOwnChoice) {
    const auto task = seed();
    const auto tool = update_scheduled_task_tool(service);
    EXPECT_FALSE(tool.definition.parameters["properties"].contains("permission_mode"));
    const json args = {{"id", task.id}, {"change_permission", true}};

    for (const auto& reply : unanswered_replies("scheduled-task-permission", "default")) {
        ToolContext ctx;
        ctx.ask_user_questions = [reply](const json&) { return reply; };
        EXPECT_FALSE(tool.execute(args.dump(), ctx).success) << reply;
        EXPECT_EQ(store->get_loop(task.id)->permission_mode, "yolo") << reply;
    }

    std::vector<json> asked;
    const auto changed = tool.execute(
        args.dump(), answering({{"scheduled-task-permission", "default"}}, &asked));
    ASSERT_TRUE(changed.success) << changed.output;
    ASSERT_EQ(asked.size(), 1u);
    EXPECT_EQ(asked[0]["id"], "scheduled-task-permission");
    EXPECT_EQ(store->get_loop(task.id)->permission_mode, "default");
    EXPECT_EQ(json::parse(changed.output)["changed"], json::array({"执行权限"}));

    // 改提示词 + 改权限:只答了权限、没确认提示词,整次修改都不保存。
    const json both = {{"id", task.id}, {"prompt", "Summarize today"}, {"change_permission", true}};
    asked.clear();
    EXPECT_FALSE(tool.execute(both.dump(), answering({{"scheduled-task-permission", "yolo"}}, &asked)).success);
    EXPECT_EQ(asked.size(), 2u);
    EXPECT_EQ(store->get_loop(task.id)->permission_mode, "default");
    EXPECT_EQ(store->get_loop(task.id)->prompt, "Summarize yesterday");
    ASSERT_TRUE(tool.execute(both.dump(), answering({{"scheduled-task-update", "save"},
                                                     {"scheduled-task-permission", "yolo"}})).success);
    EXPECT_EQ(store->get_loop(task.id)->permission_mode, "yolo");
    EXPECT_EQ(store->get_loop(task.id)->prompt, "Summarize today");
}

// 触发场景:用户说“先把这个任务停掉”“再启用它”。任务用的模型已被删除。
// 期望:只传 enabled 时和页面上的开关走同一条路,不提问,也不因为模型失效而失败;
// 停用后没有下次运行时间,启用后恢复。
TEST_F(ScheduledTaskToolTest, PauseAndResumeDoNotAskOrRevalidateTheTask) {
    const auto task = seed("Summarize yesterday", "removed-model");
    const auto tool = update_scheduled_task_tool(service);
    json args = {{"id", task.id}, {"enabled", false}};
    const auto paused = tool.execute(args.dump(), never_asks());
    ASSERT_TRUE(paused.success) << paused.output;
    EXPECT_FALSE(store->get_loop(task.id)->enabled);
    EXPECT_FALSE(store->get_loop(task.id)->next_run_at_ms);

    args["enabled"] = true;
    const auto resumed = tool.execute(args.dump(), never_asks());
    ASSERT_TRUE(resumed.success) << resumed.output;
    EXPECT_TRUE(store->get_loop(task.id)->enabled);
    EXPECT_EQ(store->get_loop(task.id)->next_run_at_ms, now + 60'000);
}

// 触发场景:任务原来开着“自动归档旧通知”,用户说“旧的直接删掉吧”,模型只传
// auto_delete_old_sessions=true。
// bug 表现(不处理互斥时):合并后两个开关同时为 true,被 CONFLICTING_SESSION_CLEANUP 拒绝。
// 期望:打开其中一个,另一个跟着关掉。没给任何可改字段时报 NO_CHANGES。
TEST_F(ScheduledTaskToolTest, TurningOnOneCleanupSwitchTurnsOffTheOther) {
    auto task = seed();
    task.auto_archive_old_sessions = true;
    ASSERT_TRUE(store->update_loop(task.id, task, now));
    const auto tool = update_scheduled_task_tool(service);
    json args = {{"id", task.id}, {"auto_delete_old_sessions", true}, {"keep_recent_sessions", 5}};
    const auto result = tool.execute(args.dump(), never_asks());
    ASSERT_TRUE(result.success) << result.output;
    const auto saved = store->get_loop(task.id);
    EXPECT_TRUE(saved->auto_delete_old_sessions);
    EXPECT_FALSE(saved->auto_archive_old_sessions);
    EXPECT_EQ(saved->keep_recent_sessions, 5);

    args = {{"id", task.id}};
    const auto empty = tool.execute(args.dump(), never_asks());
    EXPECT_FALSE(empty.success);
    EXPECT_EQ(json::parse(empty.output)["error"], "NO_CHANGES");
}

// 触发场景:用户说“把这个定时任务删了”。删除连运行记录一起清掉,无法恢复。
// 期望:查不到的 id 直接报 NOT_FOUND、不提问;查到后必须由用户本人选“删除”——取消、
// 插话、超时、策略自动采纳、选“保留”、没有提问通道,任务都还在;确认后任务消失,
// 再删一次报 NOT_FOUND。
TEST_F(ScheduledTaskToolTest, DeleteHappensOnlyAfterTheUserConfirms) {
    const auto task = seed();
    const auto tool = delete_scheduled_task_tool(service);
    json args = {{"id", "no-such-task"}};
    const auto missing = tool.execute(args.dump(), never_asks());
    EXPECT_FALSE(missing.success);
    EXPECT_EQ(json::parse(missing.output)["error"], "NOT_FOUND");

    args["id"] = task.id;
    auto replies = unanswered_replies("scheduled-task-delete", "delete");
    replies.push_back({{"answers", json::array({{{"question_id", "scheduled-task-delete"},
                                                  {"selected", json::array({"keep"})}}})}});
    for (const auto& reply : replies) {
        ToolContext ctx;
        ctx.ask_user_questions = [reply](const json&) { return reply; };
        EXPECT_FALSE(tool.execute(args.dump(), ctx).success) << reply;
        EXPECT_TRUE(store->get_loop(task.id)) << reply;
    }
    EXPECT_EQ(json::parse(tool.execute(args.dump(), {}).output)["error"], "CONFIRMATION_REQUIRED");
    EXPECT_TRUE(store->get_loop(task.id));

    std::vector<json> asked;
    const auto deleted = tool.execute(args.dump(), answering({{"scheduled-task-delete", "delete"}}, &asked));
    ASSERT_TRUE(deleted.success) << deleted.output;
    ASSERT_EQ(asked.size(), 1u);
    EXPECT_NE(asked[0]["text"].get<std::string>().find("Daily report"), std::string::npos);
    EXPECT_TRUE(json::parse(deleted.output)["deleted"].get<bool>());
    ASSERT_TRUE(deleted.summary);
    EXPECT_EQ(deleted.summary->object, "Daily report");
    EXPECT_EQ(deleted.metadata["scheduled_task"]["name"], "Daily report");
    EXPECT_FALSE(store->get_loop(task.id));
    EXPECT_EQ(json::parse(tool.execute(args.dump(), never_asks()).output)["error"], "NOT_FOUND");
}

// 触发场景:查看 / 修改 / 删除三个工具和创建工具一样按技能延迟开放。
// 期望:三个都挂在 scheduled-task 技能下并带中文触发词;修改和删除在定时任务的执行
// 会话里隐藏(一次运行不能改删任务,包括它自己);查看是只读工具,执行会话里可用。
TEST(ScheduledTaskPromptCheck, ManagementToolsShareTheSkillGateAndStayOutOfTaskRuns) {
    const auto list = list_scheduled_tasks_tool({});
    const auto update = update_scheduled_task_tool({});
    const auto remove = delete_scheduled_task_tool({});
    for (const auto* tool : {&list, &update, &remove}) {
        EXPECT_EQ(tool->activation_skill, "scheduled-task") << tool->definition.name;
        EXPECT_NE(tool->activation_hint.find("定时任务"), std::string::npos) << tool->definition.name;
    }
    EXPECT_TRUE(list.is_read_only);
    EXPECT_TRUE(list.loop_execution_refusal.empty());
    EXPECT_FALSE(update.is_read_only);
    EXPECT_FALSE(remove.is_read_only);
    EXPECT_NE(update.loop_execution_refusal.find("cannot change"), std::string::npos);
    EXPECT_NE(remove.loop_execution_refusal.find("cannot delete"), std::string::npos);
    // 服务已关闭(daemon 退出途中)时三个工具都报不可用,不崩。
    EXPECT_FALSE(list.execute("{}", {}).success);
    EXPECT_FALSE(update.execute(R"({"id":"x","enabled":false})", {}).success);
    EXPECT_FALSE(remove.execute(R"({"id":"x"})", {}).success);
}

// 触发场景:用户在对话里说「这个任务错过了就算了,别补跑」。
// 期望:不用确认就改成功,变更列表里有「错过后补跑」,存盘的任务关掉补跑。
TEST_F(ScheduledTaskToolTest, CatchUpMissedCanBeTurnedOffWithoutConfirmation) {
    const auto task = seed();
    EXPECT_TRUE(task.catch_up_missed);
    const json args = {{"id", task.id}, {"catch_up_missed", false}};
    const auto result = update_scheduled_task_tool(service).execute(args.dump(), never_asks());
    ASSERT_TRUE(result.success) << result.output;
    EXPECT_EQ(json::parse(result.output)["changed"], json::array({"错过后补跑"}));
    const auto saved = store->get_loop(task.id);
    ASSERT_TRUE(saved);
    EXPECT_FALSE(saved->catch_up_missed);
}
} // namespace

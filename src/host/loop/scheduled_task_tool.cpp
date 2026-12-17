#include "scheduled_task_tool.hpp"

#include "loop_request.hpp"
#include "loop_scheduler.hpp"
#include "config/config.hpp"
#include "llm/tool_protocol_names.hpp"
#include "utils/encoding.hpp"
#include "workspace/workspace_registry.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace acecode::loop {
namespace {
using nlohmann::json;

constexpr const char* kSkill = "scheduled-task";
constexpr const char* kListTool = "list_scheduled_tasks";
constexpr const char* kUpdateTool = "update_scheduled_task";
constexpr const char* kDeleteTool = "delete_scheduled_task";
constexpr const char* kPermissionQuestion = "scheduled-task-permission";
constexpr const char* kUpdateQuestion = "scheduled-task-update";
constexpr const char* kDeleteQuestion = "scheduled-task-delete";
// 列出全部任务时每条提示词最多带这么多字节,完整内容按 id 单独读。
constexpr std::size_t kListPromptPreviewBytes = 400;
constexpr int kDetailRunCount = 5;
// update_scheduled_task 能改的字段。执行权限不在其中:它只来自用户的应答。
constexpr const char* kPatchKeys[] = {
    "name", "prompt", "schedule", "model_name", "workspace_hash", "workspace_cwd",
    "use_worktree", "auto_archive_old_sessions", "auto_delete_old_sessions",
    "keep_recent_sessions", "catch_up_missed", "enabled"};

ToolResult failure(const std::string& code, const std::string& message) {
    return ToolResult{json{{"error", code}, {"message", message}}.dump(), false};
}

ToolResult store_failure(const StoreError& error) {
    return ToolResult{json{{"error", error.code}, {"message", error.message}}.dump(), false};
}

// 修改 / 删除的参数里只有任务 id,工具行上的任务名由结果带回:摘要给 TUI 和历史记录,
// metadata.scheduled_task 给 Web(Web 在拿不到服务端摘要时会自己用参数拼一条,
// 两者从外形上分不出来,所以它只认 metadata)。
ToolResult with_task(ToolResult result, const char* tool, const std::string& task_name) {
    result.summary = build_fallback_tool_summary(tool, {});
    result.summary->object = task_name;
    if (!task_name.empty()) result.metadata["scheduled_task"] = {{"name", task_name}};
    return result;
}

// 每条返回都带自己的摘要。否则执行边界会补一条“参数拼起来”的通用摘要,
// 工具行上显示的就成了任务 id。
template <typename Run>
auto with_row_summary(const char* tool, Run run) {
    return [tool, run = std::move(run)](const std::string& arguments, const ToolContext& ctx) -> ToolResult {
        auto result = run(arguments, ctx);
        if (!result.summary) result = with_task(std::move(result), tool, {});
        return result;
    };
}

json property(const char* type, const char* description) {
    return {{"type", type}, {"description", description}};
}

// epoch 毫秒按固定 UTC 偏移写成 "2026-12-11 09:00 UTC+08:00",模型不用自己换算。
std::string local_time_text(std::int64_t timestamp_ms, int offset_minutes) {
    const std::int64_t shifted = timestamp_ms / 1000 + static_cast<std::int64_t>(offset_minutes) * 60;
    std::int64_t days = shifted / 86400;
    std::int64_t seconds = shifted % 86400;
    if (seconds < 0) { seconds += 86400; --days; }
    days += 719468; // 1970-01-01 距 0000-03-01 的天数
    const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const auto day_of_era = static_cast<unsigned>(days - era * 146097);
    const unsigned year_of_era =
        (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
    const unsigned day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    const unsigned month_index = (5 * day_of_year + 2) / 153; // 0 = 三月
    const unsigned day = day_of_year - (153 * month_index + 2) / 5 + 1;
    const unsigned month = month_index < 10 ? month_index + 3 : month_index - 9;
    const long long year = static_cast<long long>(year_of_era) + era * 400 + (month <= 2 ? 1 : 0);
    const int offset = offset_minutes < 0 ? -offset_minutes : offset_minutes;
    char text[64];
    std::snprintf(text, sizeof(text), "%04lld-%02u-%02u %02d:%02d UTC%c%02d:%02d", year, month, day,
                  static_cast<int>(seconds / 3600), static_cast<int>(seconds % 3600 / 60),
                  offset_minutes < 0 ? '-' : '+', offset / 60, offset % 60);
    return text;
}

json task_json(const LoopDefinition& task) {
    auto item = loop_to_json(task);
    item["schedule_summary"] = schedule_summary(task.schedule);
    if (task.next_run_at_ms) {
        item["next_run_local"] =
            local_time_text(*task.next_run_at_ms, task.schedule.timezone_offset_minutes);
    }
    return item;
}

json run_json(const LoopRun& run, int offset_minutes, std::int64_t now_ms) {
    json item{{"status", to_string(run.status)}, {"scheduled_at_ms", run.scheduled_at_ms},
              {"scheduled_local", local_time_text(run.scheduled_at_ms, offset_minutes)}};
    // 与 /api/loops 同一口径:失败、等用户、长时间没动静的运行带上 attention。
    if (const char* attention = to_string(run_attention(run, now_ms))) item["attention"] = attention;
    if (!run.reason.empty()) item["reason"] = run.reason;
    if (!run.session_id.empty()) item["session_id"] = run.session_id;
    if (run.status == RunStatus::Missed && run.missed_count > 1) item["missed_count"] = run.missed_count;
    return item;
}

std::optional<std::string> task_id(const json& body) {
    if (!body.contains("id") || !body["id"].is_string()) return std::nullopt;
    auto id = trim_loop_text(body["id"].get<std::string>());
    return id.empty() ? std::nullopt : std::optional<std::string>(std::move(id));
}

// 用户没有作答:取消、插话、超时,或回合已被中止。
bool question_dismissed(const json& answer, const ToolContext& ctx) {
    return !answer.is_object() || answer.value("cancelled", false) ||
           answer.value("interjected", false) || answer.value("timed_out", false) ||
           (ctx.abort_flag && ctx.abort_flag->load());
}

// 只认用户本人的明确单选:自动采纳、未作答、自填文本都不算。没有这样的选择返回空串。
std::string chosen_option(const json& answer, const char* question_id) {
    std::string choice;
    if (!answer.contains("answers") || !answer["answers"].is_array()) return choice;
    for (const auto& item : answer["answers"]) {
        if (!item.is_object() || item.value("question_id", "") != question_id ||
            item.value("auto_selected", false) || item.value("not_answered", false) ||
            !item.contains("selected") || !item["selected"].is_array() || item["selected"].size() != 1 ||
            !item["selected"][0].is_string() || !item.value("custom_text", std::string{}).empty()) continue;
        choice = item["selected"][0].get<std::string>();
    }
    return choice;
}

json single_choice_question(const char* id, const std::string& text, const char* header, json options) {
    return {{"id", id}, {"text", text}, {"header", header}, {"multiSelect", false},
            {"options", std::move(options)}};
}

// 去掉 ASCII 空白并把 ASCII 字母转小写;中文按原字节保留。UTF-8 自同步,
// 之后按字节找子串不会跨字符误配。
std::string compact_prompt(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const unsigned char c : text) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') continue;
        out.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c));
    }
    return out;
}

bool starts_with_at(const std::string& text, std::size_t pos, const std::string& prefix) {
    return text.compare(pos, prefix.size(), prefix) == 0;
}

// 「动词 [+ 量词] + 名词」紧挨着才算创建请求:「建立定时任务」「设置一个定时任务」
// 命中,「检查昨天新增的定时任务」因为中间隔着「的」不命中,监控类提示词照常可用。
bool contains_creation_phrase(const std::string& text,
                              const std::vector<std::string>& verbs,
                              const std::vector<std::string>& quantifiers,
                              const std::vector<std::string>& nouns) {
    for (const auto& verb : verbs) {
        for (std::size_t pos = text.find(verb); pos != std::string::npos;
             pos = text.find(verb, pos + 1)) {
            std::vector<std::size_t> starts{pos + verb.size()};
            for (const auto& quantifier : quantifiers) {
                if (starts_with_at(text, starts.front(), quantifier)) {
                    starts.push_back(starts.front() + quantifier.size());
                }
            }
            for (const auto start : starts) {
                for (const auto& noun : nouns) {
                    if (starts_with_at(text, start, noun)) return true;
                }
            }
        }
    }
    return false;
}
}

bool prompt_requests_scheduled_task_creation(const std::string& prompt) {
    const std::string text = compact_prompt(prompt);
    for (const char* marker : {"/scheduled-task", "$scheduled-task", "create_scheduled_task"}) {
        if (text.find(marker) != std::string::npos) return true;
    }
    static const std::vector<std::string> zh_verbs = {
        "创建", "建立", "新建", "添加", "新增", "设置", "设定", "安排",
        "设一个", "设个", "建", "加", "弄", "搞"};
    static const std::vector<std::string> zh_quantifiers = {
        "一个新的", "一个", "一条", "一项", "一下", "新的", "个", "条", "项"};
    static const std::vector<std::string> zh_nouns = {
        "定时任务", "定时提醒", "计划任务", "周期任务"};
    static const std::vector<std::string> en_verbs = {
        "create", "add", "setup", "schedule", "make"};
    static const std::vector<std::string> en_quantifiers = {
        "another", "anew", "new", "an", "a"};
    static const std::vector<std::string> en_nouns = {
        "scheduledtask", "scheduled-task", "recurringtask", "cronjob"};
    return contains_creation_phrase(text, zh_verbs, zh_quantifiers, zh_nouns) ||
           contains_creation_phrase(text, en_verbs, en_quantifiers, en_nouns);
}

namespace {
// AI 写进任务的 prompt 仍带着“创建定时任务”的请求时的报错,创建与修改共用。
ValidationError creation_request_error() {
    return {"PROMPT_CONTAINS_CREATION_REQUEST", "prompt",
            "prompt 是每次到点要执行的内容，不能包含“建立/创建定时任务”这类创建请求，"
            "否则执行时会被当成新的建任务请求。请去掉创建定时任务和执行时间的描述，"
            "只写单次要做的事，例如把“建立定时任务，每天帮我生成代码”写成“生成代码：……”。"};
}
} // namespace

ScheduledTaskService::ScheduledTaskService(
    LoopStore& store, const AppConfig& config, std::shared_mutex& config_mutex,
    desktop::WorkspaceRegistry& workspaces, std::string projects_dir,
    LoopScheduler* scheduler, Clock clock)
    : store_(store), config_(config), config_mutex_(config_mutex),
      workspaces_(workspaces), projects_dir_(std::move(projects_dir)),
      scheduler_(scheduler), clock_(std::move(clock)) {
    if (!clock_) clock_ = [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    };
}

std::vector<std::string> ScheduledTaskService::model_names() const {
    std::shared_lock<std::shared_mutex> lock(config_mutex_);
    return loop_model_names(config_);
}

// 返回的函数只持有拷贝,不借用 service。
std::function<std::optional<std::string>(const std::string&)>
ScheduledTaskService::workspace_resolver() const {
    return [workspaces = workspaces_.list(), projects_dir = projects_dir_](
        const std::string& hash) -> std::optional<std::string> {
        for (const auto& workspace : workspaces) {
            if (workspace.hash == hash) return workspace.cwd;
        }
        if (hash.size() != 16 || !std::all_of(hash.begin(), hash.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        })) return std::nullopt;
        if (const auto workspace = desktop::load_workspace_metadata(projects_dir, hash)) {
            if (desktop::workspace_hash_matches_cwd(hash, workspace->cwd)) return workspace->cwd;
        }
        return std::nullopt;
    };
}

std::optional<LoopDefinition> ScheduledTaskService::prepare(json body, ValidationError& error) const {
    if (!body.is_object()) {
        error = {"BAD_JSON", "", "scheduled task arguments must be an object"};
        return std::nullopt;
    }
    const auto models = model_names();
    if (!body.contains("model_name")) {
        std::shared_lock<std::shared_mutex> lock(config_mutex_);
        body["model_name"] = !config_.default_model_name.empty()
            ? config_.default_model_name : (models.empty() ? "" : models.front());
    }
    const auto now = clock_();
    if (body.contains("schedule") && body["schedule"].is_object() &&
        body["schedule"].contains("kind") && body["schedule"]["kind"] == "interval" &&
        !body["schedule"].contains("anchor_ms")) body["schedule"]["anchor_ms"] = now;
    LoopDefinition definition;
    if (!parse_loop_request(body, now, models, workspace_resolver(), definition, error)) return std::nullopt;
    // prompt 是每次到点执行的内容。照抄「建立定时任务,每天帮我生成代码」这类创建
    // 请求,执行时会被当成新的建任务请求。只拦 AI 创建路径,手动表单不经过这里。
    if (prompt_requests_scheduled_task_creation(definition.prompt)) {
        error = creation_request_error();
        return std::nullopt;
    }
    ScheduleCompilation compiled;
    if (!compile_schedule(definition.schedule, now, compiled, &error)) return std::nullopt;
    return definition;
}

ToolResult ScheduledTaskService::create(const LoopDefinition& definition) {
    ValidationError validation;
    auto checked = prepare(loop_to_json(definition), validation);
    if (!checked) return failure(validation.code, validation.message);
    StoreError error;
    const auto created = store_.create_loop(std::move(*checked), clock_(), &error);
    if (!created) return store_failure(error);
    if (scheduler_) scheduler_->notify_changed();
    return ToolResult{json{{"created", true}, {"task", loop_to_json(*created)},
        {"schedule_summary", schedule_summary(created->schedule)},
        {"message", "定时任务已创建。可在定时任务页面管理，无需等待执行。"}}.dump(), true};
}

std::optional<LoopDefinition> ScheduledTaskService::find(const std::string& id,
                                                         ValidationError& error) const {
    StoreError store_error;
    auto task = id.empty() ? std::nullopt : store_.get_loop(id, &store_error);
    if (task) return task;
    if (!store_error.code.empty() && store_error.code != "NOT_FOUND") {
        error = {store_error.code, "id", store_error.message};
    } else {
        error = {"NOT_FOUND", "id", "没有这个定时任务。先用 " +
                 model_tool_name_for_native(kListTool) + " 查到任务 id。"};
    }
    return std::nullopt;
}

ToolResult ScheduledTaskService::list(const std::string& id) const {
    const auto now = clock_();
    json result{{"now_ms", now},
                {"now_local", local_time_text(now, current_timezone_offset_minutes(now))}};
    StoreError error;
    if (!id.empty()) {
        ValidationError missing;
        const auto task = find(id, missing);
        if (!task) return failure(missing.code, missing.message);
        auto item = task_json(*task);
        json runs = json::array();
        for (const auto& run : store_.list_runs(id, kDetailRunCount, &error)) {
            runs.push_back(run_json(run, task->schedule.timezone_offset_minutes, now));
        }
        if (!error.code.empty()) return store_failure(error);
        item["recent_runs"] = std::move(runs);
        result["task"] = std::move(item);
        return with_task(ToolResult{result.dump(), true}, kListTool, task->name);
    }
    const auto tasks = store_.list_loops(&error);
    if (!error.code.empty()) return store_failure(error);
    json items = json::array();
    for (const auto& task : tasks) {
        auto item = task_json(task);
        if (task.prompt.size() > kListPromptPreviewBytes) {
            item["prompt"] = truncate_utf8_prefix(task.prompt, kListPromptPreviewBytes);
            item["prompt_truncated"] = true;
        }
        const auto latest = store_.list_runs(task.id, 1, &error);
        if (!error.code.empty()) return store_failure(error);
        item["latest_run"] = latest.empty()
            ? json(nullptr) : run_json(latest.front(), task.schedule.timezone_offset_minutes, now);
        items.push_back(std::move(item));
    }
    result["tasks"] = std::move(items);
    return ToolResult{result.dump(), true};
}

std::optional<ScheduledTaskUpdate> ScheduledTaskService::plan_update(
    const std::string& id, const json& patch, ValidationError& error) const {
    const auto current = find(id, error);
    if (!current) return std::nullopt;
    json body = loop_to_json(*current);
    for (const char* key : kPatchKeys) {
        if (patch.contains(key)) body[key] = patch[key];
    }
    // 归档与删除互斥:只打开其中一个时,另一个跟着关掉。
    for (const auto& [on, off] : {
             std::pair<const char*, const char*>{"auto_archive_old_sessions", "auto_delete_old_sessions"},
             std::pair<const char*, const char*>{"auto_delete_old_sessions", "auto_archive_old_sessions"}}) {
        if (patch.contains(on) && patch[on] == true && !patch.contains(off)) body[off] = false;
    }
    const auto now = clock_();
    const bool schedule_patched = patch.contains("schedule") && patch["schedule"].is_object();
    if (schedule_patched) {
        // schedule 整体替换(换 kind 时旧字段不能残留)。没写时区的沿用任务原来的时区;
        // 间隔任务没给起点的,原来就是间隔任务则保留原起点。
        auto& schedule = body["schedule"];
        if (!schedule.contains("timezone_offset_minutes")) {
            schedule["timezone_offset_minutes"] = current->schedule.timezone_offset_minutes;
        }
        if (schedule.contains("kind") && schedule["kind"] == "interval" && !schedule.contains("anchor_ms")) {
            schedule["anchor_ms"] = current->schedule.kind == ScheduleKind::Interval
                ? current->schedule.anchor_ms : now;
        }
    }
    // 任务现有的模型和工作区始终放行:模型被删、工作区被移除之后,改名和改时间照样能
    // 保存,模型把列表里的值原样传回来也一样。换成别的模型或工作区才按现在的配置校验。
    auto models = model_names();
    models.push_back(current->model_name);
    const auto resolve = [lookup = workspace_resolver(), hash = current->workspace_hash,
                          cwd = current->workspace_cwd](
        const std::string& wanted) -> std::optional<std::string> {
        if (wanted == hash) return cwd;
        return lookup(wanted);
    };
    ScheduledTaskUpdate plan;
    plan.current = *current;
    if (!parse_loop_request(body, now, models, resolve, plan.merged, error)) return std::nullopt;
    plan.merged.id = id;
    // Permission comes only from the actual user response, never model args.
    plan.merged.permission_mode = current->permission_mode;

    const auto& before = plan.current;
    const auto& after = plan.merged;
    const bool prompt_changed = before.prompt != after.prompt;
    const bool workspace_changed = before.workspace_hash != after.workspace_hash ||
                                   before.workspace_cwd != after.workspace_cwd;
    if (before.name != after.name) plan.changed.push_back("名称");
    if (prompt_changed) plan.changed.push_back("提示词");
    if (schedule_to_json(before.schedule) != schedule_to_json(after.schedule)) {
        plan.changed.push_back("执行时间");
    }
    if (before.model_name != after.model_name) plan.changed.push_back("模型");
    if (workspace_changed) plan.changed.push_back("工作区");
    if (before.use_worktree != after.use_worktree) plan.changed.push_back("工作树");
    if (before.auto_archive_old_sessions != after.auto_archive_old_sessions ||
        before.auto_delete_old_sessions != after.auto_delete_old_sessions ||
        before.keep_recent_sessions != after.keep_recent_sessions) {
        plan.changed.push_back("旧通知清理");
    }
    if (before.catch_up_missed != after.catch_up_missed) plan.changed.push_back("错过后补跑");
    if (before.enabled != after.enabled) plan.changed.push_back(after.enabled ? "启用" : "停用");
    plan.changes_execution = prompt_changed || workspace_changed ||
                             before.use_worktree != after.use_worktree;

    // 手动表单建的任务可以带“创建定时任务”字样,所以只在这次真的改了提示词时才查。
    if (prompt_changed && prompt_requests_scheduled_task_creation(after.prompt)) {
        error = creation_request_error();
        return std::nullopt;
    }
    ScheduleCompilation compiled;
    if (!compile_schedule(after.schedule, now, compiled, &error)) {
        if (error.code == "NO_FUTURE_OCCURRENCE" && !schedule_patched) {
            error.message = "这个任务的执行时间已经过去。修改时请同时给出新的 schedule。";
        }
        return std::nullopt;
    }
    return plan;
}

ToolResult ScheduledTaskService::update(const std::string& id, const json& patch,
                                        const std::string& permission_mode,
                                        bool execution_change_confirmed) {
    ValidationError validation;
    auto plan = plan_update(id, patch, validation);
    if (!plan) return failure(validation.code, validation.message);
    const std::string name = plan->current.name;
    // 用户作答期间任务被别处改过,这次保存变成了改执行内容:不能拿先前的结论放行。
    if (plan->changes_execution && !execution_change_confirmed) {
        return with_task(failure("CONFIRMATION_REQUIRED", "任务刚被改动过，这次修改需要重新确认，请再试一次。"),
                         kUpdateTool, name);
    }
    if (!permission_mode.empty() && permission_mode != plan->merged.permission_mode) {
        plan->merged.permission_mode = permission_mode;
        plan->changed.push_back("执行权限");
    }
    if (plan->changed.empty()) {
        return with_task(ToolResult{json{{"updated", false}, {"task", task_json(plan->current)},
            {"message", "任务设置没有变化。"}}.dump(), true}, kUpdateTool, name);
    }
    StoreError error;
    const auto saved = store_.update_loop(id, plan->merged, clock_(), &error);
    if (!saved) return with_task(store_failure(error), kUpdateTool, name);
    if (scheduler_) scheduler_->notify_changed();
    return with_task(ToolResult{json{{"updated", true}, {"task", task_json(*saved)},
        {"changed", plan->changed}, {"message", "定时任务已修改。"}}.dump(), true}, kUpdateTool, saved->name);
}

ToolResult ScheduledTaskService::set_enabled(const std::string& id, bool enabled) {
    ValidationError missing;
    const auto current = find(id, missing);
    if (!current) return failure(missing.code, missing.message);
    StoreError error;
    const auto saved = store_.set_loop_enabled(id, enabled, clock_(), &error);
    if (!saved) return with_task(store_failure(error), kUpdateTool, current->name);
    if (scheduler_) scheduler_->notify_changed();
    return with_task(ToolResult{json{{"updated", true}, {"task", task_json(*saved)},
        {"changed", json::array({enabled ? "启用" : "停用"})},
        {"message", enabled ? "定时任务已启用。" : "定时任务已停用。"}}.dump(), true}, kUpdateTool, saved->name);
}

ToolResult ScheduledTaskService::remove(const std::string& id) {
    ValidationError missing;
    const auto current = find(id, missing);
    if (!current) return failure(missing.code, missing.message);
    StoreError error;
    if (!store_.delete_loop(id, &error)) return with_task(store_failure(error), kDeleteTool, current->name);
    if (scheduler_) scheduler_->notify_changed();
    return with_task(ToolResult{json{{"deleted", true}, {"id", id}, {"name", current->name},
        {"message", "定时任务已删除。"}}.dump(), true}, kDeleteTool, current->name);
}

namespace {
// 执行权限只由用户在这道题里选,创建和修改共用同一组选项。
json permission_question(const std::string& text) {
    return single_choice_question(kPermissionQuestion, text, "执行权限", json::array({
        {{"label", "完全访问权限（YOLO，推荐）"}, {"value", "yolo"}, {"recommended", true},
         {"description", "到点自动执行，工具操作无需逐次批准。"}},
        {{"label", "默认权限"}, {"value", "default"},
         {"description", "需要授权时等待你确认，可能暂停执行。"}}
    }));
}

json schedule_schema(const char* description) {
    auto schedule = property("object", description);
    schedule["properties"] = {
        {"kind", {{"type", "string"}, {"enum", {"period", "interval", "once"}}}},
        {"period", {{"type", "string"}, {"enum", {"daily", "workdays", "weekly"}}}},
        {"weekdays", {{"type", "array"}, {"items", {{"type", "integer"}, {"minimum", 0}, {"maximum", 6}}}}},
        {"hour", {{"type", "integer"}, {"minimum", 0}, {"maximum", 23}}},
        {"minute", {{"type", "integer"}, {"minimum", 0}, {"maximum", 59}}},
        {"interval_value", property("integer", "Positive interval length.")},
        {"interval_unit", {{"type", "string"}, {"enum", {"minutes", "hours", "days"}}}},
        {"anchor_ms", property("integer", "Interval anchor; defaults to now.")},
        {"once_at_ms", property("integer", "Required for a one-time task.")},
        {"timezone_offset_minutes", property("integer", "Defaults to daemon local UTC offset.")},
        {"valid_from_ms", property("integer", "Optional inclusive start of validity.")},
        {"valid_until_ms", property("integer", "Optional inclusive end of validity.")}};
    schedule["required"] = json::array({"kind"});
    schedule["additionalProperties"] = false;
    return schedule;
}

json update_question(const ScheduledTaskUpdate& plan) {
    std::string changed;
    for (const auto& item : plan.changed) {
        if (!changed.empty()) changed += "、";
        changed += item;
    }
    return single_choice_question(kUpdateQuestion,
        "保存对定时任务“" + plan.current.name + "”的修改？", "修改定时任务", json::array({
            {{"label", "保存修改"}, {"value", "save"}, {"description", "修改：" + changed}},
            {{"label", "不修改"}, {"value", "keep"}}
        }));
}

json delete_question(const std::string& name) {
    return single_choice_question(kDeleteQuestion, "删除定时任务“" + name + "”？", "删除定时任务",
        json::array({
            {{"label", "删除"}, {"value", "delete"}, {"description", "运行记录一并删除，无法恢复。"}},
            {{"label", "保留"}, {"value", "keep"}}
        }));
}
} // namespace

ToolImpl create_scheduled_task_tool(std::weak_ptr<ScheduledTaskService> service) {
    ToolImpl tool;
    tool.definition.name = "create_scheduled_task";
    tool.definition.description =
        "Create an ACECode scheduled task using the same store and scheduler as manual creation. "
        "Load the scheduled-task skill first. This tool asks the user to choose execution permissions "
        "(YOLO recommended) before saving. On success, report the task and next run; do not wait for execution.";
    const auto schedule = schedule_schema(
        "Same schedule fields as the manual scheduled task form. Epoch values are milliseconds.");
    tool.definition.parameters = {{"type", "object"}, {"properties", {
        {"name", property("string", "Short user-visible task name.")},
        {"prompt", property("string",
            "What to do in ONE run when the task is due, as a direct instruction. "
            "Never include the request to create a scheduled task or the schedule itself; "
            "the scheduler handles timing. E.g. user '建立定时任务，每天帮我生成代码' -> "
            "prompt '生成代码：<what to generate>'.")},
        {"schedule", schedule},
        {"model_name", property("string", "Saved model name or desktop account model name; omitted uses the manual form default.")},
        {"workspace_hash", property("string", "Optional registered workspace hash, paired with workspace_cwd.")},
        {"workspace_cwd", property("string", "Optional registered workspace path; omit both for reminders without a project.")},
        {"use_worktree", property("boolean", "Use an isolated worktree; default false, like manual creation.")},
        {"auto_archive_old_sessions", property("boolean",
            "Each run creates a session (notification). When true, every new run archives this task's older "
            "run sessions, keeping the newest keep_recent_sessions. Default false; mutually exclusive with "
            "auto_delete_old_sessions.")},
        {"auto_delete_old_sessions", property("boolean",
            "Like auto_archive_old_sessions but permanently deletes the older run sessions. Default false; "
            "only when the user asks to delete old ones. Mutually exclusive with auto_archive_old_sessions.")},
        {"keep_recent_sessions", {{"type", "integer"}, {"minimum", 1}, {"maximum", kMaxKeepRecentSessions},
            {"description", "How many recent run sessions to keep when auto archive/delete is on; default 3."}}},
        {"catch_up_missed", property("boolean",
            "When runs are missed because the computer was asleep or ACECode was not running, run once "
            "as soon as it is back (several missed runs still run once). Default true; set false only "
            "when the user does not want missed runs made up.")}}},
        {"required", json::array({"name", "prompt", "schedule"})}, {"additionalProperties", false}};
    tool.activation_skill = kSkill;
    tool.activation_hint =
        "the user wants something done or a reminder sent later, at a set time, or repeatedly "
        "(定时 / 每天 / 每周 / 工作日 / 每隔 N 分钟 / 明天 9 点 / 建立定时任务). Use it instead of OS "
        "schedulers (cron, Task Scheduler, launchd), sleep loops, or doing the work right away.";
    tool.loop_execution_refusal =
        "create_scheduled_task is not available while a scheduled task is running. This run is "
        "one execution of an existing scheduled task and the scheduler already handles timing. "
        "If the task text asks to create a scheduled task or describes a schedule, that is the "
        "original creation wording: do the underlying work once now and do not schedule anything.";
    tool.requires_serial_execution = true;
    tool.execute = [service](const std::string& arguments, const ToolContext& ctx) {
        auto body = json::parse(arguments, nullptr, false);
        if (!body.is_object()) return failure("BAD_JSON", "arguments must be an object");
        // Permission comes only from the actual user response, never model args.
        body.erase("permission_mode");
        body.erase("id");
        body["enabled"] = true;
        ValidationError error;
        std::optional<LoopDefinition> definition;
        {
            const auto owner = service.lock();
            if (!owner) return failure("LOOP_UNAVAILABLE", "定时任务服务不可用。");
            definition = owner->prepare(std::move(body), error);
        }
        if (!definition) return failure(error.code, error.message);
        if (!ctx.ask_user_questions) return failure("PERMISSION_REQUIRED", "请在支持权限提问的聊天中创建定时任务。");
        if (ctx.abort_flag && ctx.abort_flag->load()) return failure("CANCELLED", "已取消创建定时任务。");
        const auto answer = ctx.ask_user_questions(json::array({permission_question(
            "定时任务“" + definition->name + "”使用哪种执行权限？")}));
        if (question_dismissed(answer, ctx)) {
            return failure("CANCELLED", "尚未确认权限，未创建定时任务。");
        }
        const std::string permission = chosen_option(answer, kPermissionQuestion);
        if (permission != "yolo" && permission != "default") {
            return failure("PERMISSION_REQUIRED", "未选择执行权限，未创建定时任务。请重新选择权限后再试。");
        }
        definition->permission_mode = permission;
        const auto owner = service.lock();
        if (!owner) return failure("LOOP_UNAVAILABLE", "定时任务服务已关闭。");
        return owner->create(*definition);
    };
    return tool;
}

ToolImpl list_scheduled_tasks_tool(std::weak_ptr<ScheduledTaskService> service) {
    ToolImpl tool;
    tool.definition.name = "list_scheduled_tasks";
    tool.definition.description =
        "List ACECode scheduled tasks: id, name, schedule, next run, enabled state and latest run. "
        "Pass id to read one task in full (complete prompt and its recent runs). "
        "Load the scheduled-task skill first.";
    tool.definition.parameters = {{"type", "object"}, {"properties", {
        {"id", property("string", "Optional task id; omit to list every task.")}}},
        {"additionalProperties", false}};
    tool.is_read_only = true;
    tool.activation_skill = kSkill;
    tool.activation_hint =
        "the user asks which scheduled tasks exist, when they run next, or how recent runs went "
        "(有哪些定时任务 / 定时任务跑了吗).";
    tool.execute = with_row_summary(kListTool, [service](const std::string& arguments, const ToolContext&) {
        const auto body = json::parse(arguments.empty() ? std::string("{}") : arguments, nullptr, false);
        if (!body.is_object()) return failure("BAD_JSON", "arguments must be an object");
        const auto owner = service.lock();
        if (!owner) return failure("LOOP_UNAVAILABLE", "定时任务服务不可用。");
        return owner->list(task_id(body).value_or(std::string{}));
    });
    return tool;
}

ToolImpl update_scheduled_task_tool(std::weak_ptr<ScheduledTaskService> service) {
    ToolImpl tool;
    tool.definition.name = "update_scheduled_task";
    tool.definition.description =
        "Change an existing ACECode scheduled task: rename it, edit its prompt, schedule, model, "
        "project or old-notification cleanup, or pause / resume it with enabled. Only the fields you pass "
        "change. Load the scheduled-task skill first and get the id from list_scheduled_tasks. Changing "
        "the prompt, project or worktree asks the user to confirm before saving.";
    tool.definition.parameters = {{"type", "object"}, {"properties", {
        {"id", property("string", "Task id from list_scheduled_tasks.")},
        {"name", property("string", "New task name.")},
        {"prompt", property("string",
            "New instruction for ONE run. Same rule as creation: no request to create a scheduled task "
            "and no schedule wording.")},
        {"schedule", schedule_schema(
            "Replaces the whole schedule. Start from the task's current schedule in list_scheduled_tasks "
            "and pass the complete object with your changes. Epoch values are milliseconds.")},
        {"model_name", property("string", "Saved model name or desktop account model name.")},
        {"workspace_hash", property("string", "Registered workspace hash, paired with workspace_cwd.")},
        {"workspace_cwd", property("string",
            "Registered workspace path. Pass both workspace fields as empty strings to detach the task "
            "from its project.")},
        {"use_worktree", property("boolean", "Run in an isolated worktree.")},
        {"auto_archive_old_sessions", property("boolean",
            "Archive this task's older run sessions on every new run, keeping keep_recent_sessions.")},
        {"auto_delete_old_sessions", property("boolean",
            "Permanently delete the older run sessions instead; only when the user asks to delete them.")},
        {"keep_recent_sessions", {{"type", "integer"}, {"minimum", 1}, {"maximum", kMaxKeepRecentSessions},
            {"description", "How many recent run sessions to keep when auto archive/delete is on."}}},
        {"catch_up_missed", property("boolean",
            "Run once after missed runs (computer asleep or ACECode not running); false only records them "
            "as missed.")},
        {"enabled", property("boolean", "false pauses the task; true resumes it.")},
        {"change_permission", property("boolean",
            "Set true only when the user asks to change the execution permission. The tool then asks "
            "the user to choose; there is no way to pass the permission as an argument.")}}},
        {"required", json::array({"id"})}, {"additionalProperties", false}};
    tool.activation_skill = kSkill;
    tool.activation_hint =
        "the user wants to change, pause or resume an existing scheduled task "
        "(修改 / 改时间 / 停用 / 启用定时任务).";
    tool.loop_execution_refusal =
        "update_scheduled_task is not available while a scheduled task is running. A run cannot change "
        "scheduled tasks, including its own. Finish this run's work and say in the reply what should be "
        "changed; the user can change it from a normal chat or the Scheduled Tasks page.";
    tool.requires_serial_execution = true;
    tool.execute = with_row_summary(kUpdateTool, [service](const std::string& arguments, const ToolContext& ctx) {
        const auto body = json::parse(arguments, nullptr, false);
        if (!body.is_object()) return failure("BAD_JSON", "arguments must be an object");
        const auto id = task_id(body);
        if (!id) {
            return failure("MISSING_ID", "需要任务 id。先用 " + model_tool_name_for_native(kListTool) +
                                             " 查到要改的任务。");
        }
        // Permission comes only from the actual user response, never model args:
        // 补丁只收 kPatchKeys 里的字段,permission_mode 不在其中。
        json patch = json::object();
        for (const char* key : kPatchKeys) {
            if (body.contains(key) && !body[key].is_null()) patch[key] = body[key];
        }
        const bool change_permission = body.contains("change_permission") && body["change_permission"] == true;
        if (patch.empty() && !change_permission) return failure("NO_CHANGES", "没有给出要修改的内容。");

        // 只启停:与页面上的开关同一条路,不重新校验任务的其它内容。
        if (!change_permission && patch.size() == 1 && patch.contains("enabled") &&
            patch["enabled"].is_boolean()) {
            const auto owner = service.lock();
            if (!owner) return failure("LOOP_UNAVAILABLE", "定时任务服务不可用。");
            return owner->set_enabled(*id, patch["enabled"].get<bool>());
        }

        ValidationError error;
        std::optional<ScheduledTaskUpdate> plan;
        {
            const auto owner = service.lock();
            if (!owner) return failure("LOOP_UNAVAILABLE", "定时任务服务不可用。");
            plan = owner->plan_update(*id, patch, error);
        }
        if (!plan) return failure(error.code, error.message);
        const std::string name = plan->current.name;
        std::string permission;
        if (plan->changes_execution || change_permission) {
            if (!ctx.ask_user_questions) {
                return with_task(failure("CONFIRMATION_REQUIRED",
                    "这项修改需要用户确认。请在支持提问的聊天中修改，或到定时任务页面修改。"), kUpdateTool, name);
            }
            if (ctx.abort_flag && ctx.abort_flag->load()) {
                return with_task(failure("CANCELLED", "已取消修改定时任务。"), kUpdateTool, name);
            }
            json questions = json::array();
            if (plan->changes_execution) questions.push_back(update_question(*plan));
            if (change_permission) {
                questions.push_back(permission_question("定时任务“" + name + "”改用哪种执行权限？"));
            }
            const auto answer = ctx.ask_user_questions(questions);
            if (question_dismissed(answer, ctx)) {
                return with_task(failure("CANCELLED", "尚未确认，未修改定时任务。"), kUpdateTool, name);
            }
            if (plan->changes_execution && chosen_option(answer, kUpdateQuestion) != "save") {
                return with_task(failure("DECLINED", "用户没有确认这次修改，定时任务保持原样。"),
                                 kUpdateTool, name);
            }
            if (change_permission) {
                permission = chosen_option(answer, kPermissionQuestion);
                if (permission != "yolo" && permission != "default") {
                    return with_task(failure("PERMISSION_REQUIRED", "未选择执行权限，未修改定时任务。"),
                                     kUpdateTool, name);
                }
            }
        }
        const auto owner = service.lock();
        if (!owner) return failure("LOOP_UNAVAILABLE", "定时任务服务已关闭。");
        return owner->update(*id, patch, permission, plan->changes_execution);
    });
    return tool;
}

ToolImpl delete_scheduled_task_tool(std::weak_ptr<ScheduledTaskService> service) {
    ToolImpl tool;
    tool.definition.name = "delete_scheduled_task";
    tool.definition.description =
        "Delete an ACECode scheduled task together with its run history. Load the scheduled-task skill "
        "first and get the id from list_scheduled_tasks. The tool asks the user to confirm; to stop future "
        "runs without losing the task, pause it with update_scheduled_task instead.";
    tool.definition.parameters = {{"type", "object"}, {"properties", {
        {"id", property("string", "Task id from list_scheduled_tasks.")}}},
        {"required", json::array({"id"})}, {"additionalProperties", false}};
    tool.activation_skill = kSkill;
    tool.activation_hint = "the user wants to remove an existing scheduled task (删除 / 取消定时任务).";
    tool.loop_execution_refusal =
        "delete_scheduled_task is not available while a scheduled task is running. A run cannot delete "
        "scheduled tasks, including its own. Finish this run's work and say in the reply what should be "
        "deleted; the user can delete it from a normal chat or the Scheduled Tasks page.";
    tool.requires_serial_execution = true;
    tool.execute = with_row_summary(kDeleteTool, [service](const std::string& arguments, const ToolContext& ctx) {
        const auto body = json::parse(arguments, nullptr, false);
        if (!body.is_object()) return failure("BAD_JSON", "arguments must be an object");
        const auto id = task_id(body);
        if (!id) {
            return failure("MISSING_ID", "需要任务 id。先用 " + model_tool_name_for_native(kListTool) +
                                             " 查到要删的任务。");
        }
        ValidationError error;
        std::optional<LoopDefinition> task;
        {
            const auto owner = service.lock();
            if (!owner) return failure("LOOP_UNAVAILABLE", "定时任务服务不可用。");
            task = owner->find(*id, error);
        }
        if (!task) return failure(error.code, error.message);
        if (!ctx.ask_user_questions) {
            return with_task(failure("CONFIRMATION_REQUIRED",
                "删除需要用户确认。请在支持提问的聊天中删除，或到定时任务页面删除。"), kDeleteTool, task->name);
        }
        if (ctx.abort_flag && ctx.abort_flag->load()) {
            return with_task(failure("CANCELLED", "已取消删除定时任务。"), kDeleteTool, task->name);
        }
        const auto answer = ctx.ask_user_questions(json::array({delete_question(task->name)}));
        if (question_dismissed(answer, ctx)) {
            return with_task(failure("CANCELLED", "尚未确认，未删除定时任务。"), kDeleteTool, task->name);
        }
        if (chosen_option(answer, kDeleteQuestion) != "delete") {
            return with_task(failure("DECLINED", "用户没有确认删除，定时任务保留。"), kDeleteTool, task->name);
        }
        const auto owner = service.lock();
        if (!owner) return failure("LOOP_UNAVAILABLE", "定时任务服务已关闭。");
        return owner->remove(*id);
    });
    return tool;
}

void register_scheduled_task_tools(ToolExecutor& tools,
                                   const std::shared_ptr<ScheduledTaskService>& service) {
    tools.register_tool(create_scheduled_task_tool(service));
    tools.register_tool(list_scheduled_tasks_tool(service));
    tools.register_tool(update_scheduled_task_tool(service));
    tools.register_tool(delete_scheduled_task_tool(service));
}

} // namespace acecode::loop

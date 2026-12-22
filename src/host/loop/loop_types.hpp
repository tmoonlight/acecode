#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace acecode::loop {

enum class ScheduleKind { Period, Interval, Once };
enum class PeriodKind { Daily, Workdays, Weekly };
enum class IntervalUnit { Minutes, Hours, Days };
enum class RunStatus { Scheduled, Running, WaitingUser, Completed, Failed, Missed };
// 一次运行要不要让用户来看(运行失败、等人确认、长时间没动静)。按读取时刻推导,不落盘。
enum class RunAttention { None, Failed, WaitingUser, Stalled };

constexpr int kDefaultKeepRecentSessions = 3;
constexpr int kMaxKeepRecentSessions = 100;
// 执行中的运行这么久没有任何会话事件,就算卡住:模型请求挂死、daemon 被强杀后留下的记录都落在这里。
// 取得比模型请求超时和 bash 前台超时都长,正常在跑的任务不会被误判。
constexpr std::int64_t kLoopRunStallMs = 30LL * 60 * 1000;
// 会话事件刷新「最后活动时间」的最短间隔,免得每个 token 都写一次库。
constexpr std::int64_t kLoopRunActivityWriteMs = 60LL * 1000;

struct LoopSchedule {
    ScheduleKind kind = ScheduleKind::Period;

    // Period schedule. weekdays use 0=Sunday ... 6=Saturday.
    PeriodKind period = PeriodKind::Daily;
    std::vector<int> weekdays;
    int hour = 9;
    int minute = 0;

    // Interval schedule. anchor_ms is the first candidate occurrence.
    int interval_value = 1;
    IntervalUnit interval_unit = IntervalUnit::Hours;
    std::int64_t anchor_ms = 0;

    // Once schedule.
    std::int64_t once_at_ms = 0;

    // Wall-clock period schedules use this fixed local offset. The API fills
    // the daemon's current local offset when the client omits it.
    int timezone_offset_minutes = 0;

    std::optional<std::int64_t> valid_from_ms;
    std::optional<std::int64_t> valid_until_ms;
};

struct LoopDefinition {
    std::string id;
    std::string name;
    std::string prompt;
    std::string workspace_hash;
    std::string workspace_cwd;
    std::string model_name;
    std::string permission_mode = "yolo"; // default | yolo
    bool use_worktree = false;
    // 每次新一轮运行开始后,只留这个任务最近 keep_recent_sessions 个可见会话,
    // 更早的归档或永久删除。两个开关互斥,都关时不清理。
    bool auto_archive_old_sessions = false;
    bool auto_delete_old_sessions = false;
    int keep_recent_sessions = kDefaultKeepRecentSessions;
    // 离线 / 休眠期间错过的到点,下次调度器看到时合并成一次运行(错过 N 次也只跑一次,
    // 按最近错过的那次时间);关掉时照旧记为错过、不补跑。
    bool catch_up_missed = true;
    LoopSchedule schedule;
    std::string schedule_expr;
    std::optional<std::int64_t> next_run_at_ms;
    bool enabled = true;
    std::int64_t created_at_ms = 0;
    std::int64_t updated_at_ms = 0;
};

struct LoopRunSession {
    std::string id;
    // Empty means a no-workspace run. Absent means the row predates scope tracking.
    std::optional<std::string> workspace_cwd;
    std::string run_id;
    bool finished = false; // 运行已结束;没结束的会话可能还没来得及落盘
};

struct LoopRun {
    std::string id;
    std::string loop_id;
    std::int64_t scheduled_at_ms = 0;
    std::optional<std::int64_t> started_at_ms;
    std::optional<std::int64_t> finished_at_ms;
    RunStatus status = RunStatus::Scheduled;
    std::string reason;
    std::int64_t missed_count = 1;
    std::string session_id;
    std::string worktree_path;
    std::string worktree_branch;
    std::string owner_id;
    // 运行结束时主 checkout 里新出现的改动路径(只有真的建了 worktree 的 run
    // 才记录):worktree 之外的写入说明有东西绕过了写边界,UI 据此显示警告。
    std::vector<std::string> workspace_touched;
    // 运行中最近一次看到会话事件的时间(按 kLoopRunActivityWriteMs 节流);旧版本写下的记录没有。
    std::optional<std::int64_t> last_activity_at_ms;
};

struct ValidationError {
    std::string code;
    std::string field;
    std::string message;
};

const char* to_string(ScheduleKind value);
const char* to_string(PeriodKind value);
const char* to_string(IntervalUnit value);
const char* to_string(RunStatus value);
// None 返回 nullptr,其余为 "failed" / "waiting_user" / "stalled"。
const char* to_string(RunAttention value);

std::optional<ScheduleKind> parse_schedule_kind(const std::string& value);
std::optional<PeriodKind> parse_period_kind(const std::string& value);
std::optional<IntervalUnit> parse_interval_unit(const std::string& value);
std::optional<RunStatus> parse_run_status(const std::string& value);

std::string trim_loop_text(const std::string& value);
void normalize_loop_definition(LoopDefinition& value);
bool validate_loop_schedule(const LoopSchedule& value, ValidationError* error = nullptr);
bool validate_loop_definition(const LoopDefinition& value, ValidationError* error = nullptr);

nlohmann::json schedule_to_json(const LoopSchedule& value);
bool schedule_from_json(const nlohmann::json& json,
                        LoopSchedule& out,
                        ValidationError* error = nullptr);
nlohmann::json loop_to_json(const LoopDefinition& value, bool include_internal = false);
bool loop_from_json(const nlohmann::json& json,
                    LoopDefinition& out,
                    ValidationError* error = nullptr);
nlohmann::json run_to_json(const LoopRun& value);
// 同上,另带 now_ms 时刻推导出的 attention(没有要注意的是 null)。
nlohmann::json run_to_json(const LoopRun& value, std::int64_t now_ms);
RunAttention run_attention(const LoopRun& value, std::int64_t now_ms);

} // namespace acecode::loop

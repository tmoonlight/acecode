#include "loop_store.hpp"

#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"
#include "utils/generated_file_names.hpp"
#include "utils/uuid.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <limits>
#include <unordered_set>
#include <utility>

namespace acecode::loop {

namespace {

constexpr int kSchemaVersion = 9;

constexpr const char* kCreateLoopRuns =
    "CREATE TABLE IF NOT EXISTS loop_runs("
    "id TEXT PRIMARY KEY,loop_id TEXT NOT NULL,scheduled_at_ms INTEGER NOT NULL,"
    "started_at_ms INTEGER NULL,finished_at_ms INTEGER NULL,status TEXT NOT NULL,"
    "reason TEXT NOT NULL DEFAULT '',missed_count INTEGER NOT NULL DEFAULT 1,"
    "session_id TEXT NOT NULL DEFAULT '',worktree_path TEXT NOT NULL DEFAULT '',"
    "worktree_branch TEXT NOT NULL DEFAULT '',owner_id TEXT NOT NULL DEFAULT '',"
    "workspace_touched TEXT NOT NULL DEFAULT '',workspace_cwd TEXT,"
    "is_manual INTEGER NOT NULL DEFAULT 0,last_activity_at_ms INTEGER NULL,"
    "session_settled INTEGER NULL,"
    "FOREIGN KEY(loop_id) REFERENCES loops(id) ON DELETE CASCADE);";

void set_error(StoreError* error, const std::string& code, const std::string& message) {
    if (!error) return;
    error->code = code;
    error->message = message;
}

std::string sqlite_message(sqlite3* db, const std::string& prefix) {
    return prefix + (db ? ": " + std::string(sqlite3_errmsg(db)) : std::string{});
}

bool exec_sql(sqlite3* db, const char* sql, StoreError* error) {
    char* raw = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &raw);
    if (rc == SQLITE_OK) return true;
    const std::string message = raw ? raw : (db ? sqlite3_errmsg(db) : "sqlite error");
    sqlite3_free(raw);
    set_error(error, "SQLITE_ERROR", message);
    return false;
}

class Statement {
public:
    Statement(sqlite3* db, const char* sql, StoreError* error) {
        if (sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr) != SQLITE_OK) {
            set_error(error, "SQLITE_ERROR", sqlite_message(db, "prepare failed"));
        }
    }
    ~Statement() { if (stmt_) sqlite3_finalize(stmt_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    sqlite3_stmt* get() const { return stmt_; }
    explicit operator bool() const { return stmt_ != nullptr; }
private:
    sqlite3_stmt* stmt_ = nullptr;
};

bool table_has_column(sqlite3* db,
                      const char* table,
                      const char* column,
                      bool& found,
                      StoreError* error) {
    found = false;
    const std::string sql = "PRAGMA table_info(" + std::string(table) + ");";
    Statement stmt(db, sql.c_str(), error);
    if (!stmt) return false;
    int rc = SQLITE_ROW;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        const unsigned char* value = sqlite3_column_text(stmt.get(), 1);
        if (value && std::string(reinterpret_cast<const char*>(value)) == column) {
            found = true;
        }
    }
    if (rc != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db, "inspect schema failed"));
        return false;
    }
    return true;
}

bool bind_text(sqlite3_stmt* stmt, int index, const std::string& value) {
    return sqlite3_bind_text(stmt, index, value.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK;
}

bool bind_i64(sqlite3_stmt* stmt, int index, std::int64_t value) {
    return sqlite3_bind_int64(stmt, index, static_cast<sqlite3_int64>(value)) == SQLITE_OK;
}

bool bind_optional_i64(sqlite3_stmt* stmt, int index,
                       const std::optional<std::int64_t>& value) {
    return value ? bind_i64(stmt, index, *value)
                 : sqlite3_bind_null(stmt, index) == SQLITE_OK;
}

std::string column_text(sqlite3_stmt* stmt, int index) {
    const unsigned char* value = sqlite3_column_text(stmt, index);
    return value ? reinterpret_cast<const char*>(value) : std::string{};
}

std::optional<std::int64_t> column_optional_i64(sqlite3_stmt* stmt, int index) {
    if (sqlite3_column_type(stmt, index) == SQLITE_NULL) return std::nullopt;
    return static_cast<std::int64_t>(sqlite3_column_int64(stmt, index));
}

LoopDefinition loop_from_row(sqlite3_stmt* stmt, StoreError* error) {
    LoopDefinition value;
    value.id = column_text(stmt, 0);
    value.name = column_text(stmt, 1);
    value.prompt = column_text(stmt, 2);
    value.workspace_hash = column_text(stmt, 3);
    value.workspace_cwd = column_text(stmt, 4);
    value.model_name = column_text(stmt, 5);
    value.permission_mode = column_text(stmt, 6);
    value.use_worktree = sqlite3_column_int(stmt, 7) != 0;
    const std::string schedule_json = column_text(stmt, 8);
    value.schedule_expr = column_text(stmt, 9);
    value.next_run_at_ms = column_optional_i64(stmt, 10);
    value.enabled = sqlite3_column_int(stmt, 11) != 0;
    value.created_at_ms = static_cast<std::int64_t>(sqlite3_column_int64(stmt, 12));
    value.updated_at_ms = static_cast<std::int64_t>(sqlite3_column_int64(stmt, 13));
    value.auto_archive_old_sessions = sqlite3_column_int(stmt, 14) != 0;
    value.auto_delete_old_sessions = sqlite3_column_int(stmt, 15) != 0;
    value.keep_recent_sessions = sqlite3_column_int(stmt, 16);
    value.catch_up_missed = sqlite3_column_int(stmt, 17) != 0;
    try {
        ValidationError validation;
        if (!schedule_from_json(nlohmann::json::parse(schedule_json), value.schedule, &validation)) {
            set_error(error, "CORRUPT_SCHEDULE", validation.message);
            value.id.clear();
        }
    } catch (const std::exception& e) {
        set_error(error, "CORRUPT_SCHEDULE", e.what());
        value.id.clear();
    }
    return value;
}

LoopRun run_from_row(sqlite3_stmt* stmt) {
    LoopRun value;
    value.id = column_text(stmt, 0);
    value.loop_id = column_text(stmt, 1);
    value.scheduled_at_ms = static_cast<std::int64_t>(sqlite3_column_int64(stmt, 2));
    value.started_at_ms = column_optional_i64(stmt, 3);
    value.finished_at_ms = column_optional_i64(stmt, 4);
    value.status = parse_run_status(column_text(stmt, 5)).value_or(RunStatus::Failed);
    value.reason = column_text(stmt, 6);
    value.missed_count = static_cast<std::int64_t>(sqlite3_column_int64(stmt, 7));
    value.session_id = column_text(stmt, 8);
    value.worktree_path = column_text(stmt, 9);
    value.worktree_branch = column_text(stmt, 10);
    value.owner_id = column_text(stmt, 11);
    if (sqlite3_column_count(stmt) > 12) {
        // 换行分隔;路径本身不含换行(git status 会把它转义)。
        const std::string joined = column_text(stmt, 12);
        std::size_t start = 0;
        while (start < joined.size()) {
            std::size_t end = joined.find('\n', start);
            if (end == std::string::npos) end = joined.size();
            if (end > start) value.workspace_touched.push_back(joined.substr(start, end - start));
            start = end + 1;
        }
    }
    if (sqlite3_column_count(stmt) > 13) value.last_activity_at_ms = column_optional_i64(stmt, 13);
    return value;
}

constexpr const char* kLoopSelectColumns =
    "id,name,prompt,workspace_hash,workspace_cwd,model_name,permission_mode,"
    "use_worktree,schedule_json,schedule_expr,next_run_at_ms,enabled,created_at_ms,updated_at_ms,"
    "auto_archive_old_sessions,auto_delete_old_sessions,keep_recent_sessions,catch_up_missed";

// 一个任务的运行记录,从新到旧。
constexpr const char* kSelectRunsOfLoop =
    "SELECT id,loop_id,scheduled_at_ms,started_at_ms,finished_at_ms,status,reason,"
    "missed_count,session_id,worktree_path,worktree_branch,owner_id,workspace_touched,"
    "last_activity_at_ms "
    "FROM loop_runs WHERE loop_id=? ORDER BY scheduled_at_ms DESC,rowid DESC LIMIT ?;";

bool bind_loop_write(sqlite3_stmt* stmt, const LoopDefinition& value, bool include_id) {
    int i = 1;
    if (include_id && !bind_text(stmt, i++, value.id)) return false;
    return bind_text(stmt, i++, value.name) &&
           bind_text(stmt, i++, value.prompt) &&
           bind_text(stmt, i++, value.workspace_hash) &&
           bind_text(stmt, i++, value.workspace_cwd) &&
           bind_text(stmt, i++, value.model_name) &&
           bind_text(stmt, i++, value.permission_mode) &&
           sqlite3_bind_int(stmt, i++, value.use_worktree ? 1 : 0) == SQLITE_OK &&
           bind_text(stmt, i++, schedule_to_json(value.schedule).dump()) &&
           bind_text(stmt, i++, value.schedule_expr) &&
           bind_optional_i64(stmt, i++, value.next_run_at_ms) &&
           sqlite3_bind_int(stmt, i++, value.enabled ? 1 : 0) == SQLITE_OK &&
           bind_i64(stmt, i++, value.created_at_ms) &&
           bind_i64(stmt, i++, value.updated_at_ms) &&
           sqlite3_bind_int(stmt, i++, value.auto_archive_old_sessions ? 1 : 0) == SQLITE_OK &&
           sqlite3_bind_int(stmt, i++, value.auto_delete_old_sessions ? 1 : 0) == SQLITE_OK &&
           sqlite3_bind_int(stmt, i++, value.keep_recent_sessions) == SQLITE_OK &&
           sqlite3_bind_int(stmt, i++, value.catch_up_missed ? 1 : 0) == SQLITE_OK;
}

// UPDATE loops 语句里 WHERE id=? 的参数位置:bind_loop_write(不含 id)写完 17 个字段之后的下一个。
// 加字段时改这里,不要在调用处写死数字(写错时 WHERE 绑成 NULL,更新 0 行却当成成功)。
constexpr int kLoopUpdateIdParam = 18;

bool is_terminal(RunStatus status) {
    return status == RunStatus::Completed || status == RunStatus::Failed ||
           status == RunStatus::Missed;
}

enum class RunTrigger { Scheduled, Manual };

bool insert_run(sqlite3* db, const LoopRun& run, StoreError* error,
                RunTrigger trigger = RunTrigger::Scheduled) {
    Statement stmt(db,
        "INSERT INTO loop_runs(id,loop_id,scheduled_at_ms,started_at_ms,finished_at_ms,"
        "status,reason,missed_count,session_id,worktree_path,worktree_branch,owner_id,workspace_cwd,is_manual,"
        "last_activity_at_ms) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,(SELECT workspace_cwd FROM loops WHERE id=?),?,?);", error);
    if (!stmt) return false;
    const bool bound = bind_text(stmt.get(), 1, run.id) &&
        bind_text(stmt.get(), 2, run.loop_id) &&
        bind_i64(stmt.get(), 3, run.scheduled_at_ms) &&
        bind_optional_i64(stmt.get(), 4, run.started_at_ms) &&
        bind_optional_i64(stmt.get(), 5, run.finished_at_ms) &&
        bind_text(stmt.get(), 6, to_string(run.status)) &&
        bind_text(stmt.get(), 7, run.reason) &&
        bind_i64(stmt.get(), 8, run.missed_count) &&
        bind_text(stmt.get(), 9, run.session_id) &&
        bind_text(stmt.get(), 10, run.worktree_path) &&
        bind_text(stmt.get(), 11, run.worktree_branch) &&
        bind_text(stmt.get(), 12, run.owner_id) && bind_text(stmt.get(), 13, run.loop_id) &&
        sqlite3_bind_int(stmt.get(), 14, trigger == RunTrigger::Manual) == SQLITE_OK &&
        bind_optional_i64(stmt.get(), 15, run.last_activity_at_ms ? run.last_activity_at_ms
                                                                  : run.started_at_ms);
    if (!bound || sqlite3_step(stmt.get()) != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db, "insert run failed"));
        return false;
    }
    return true;
}

bool update_next_run(sqlite3* db,
                     const std::string& loop_id,
                     const std::optional<std::int64_t>& next,
                     std::int64_t now_ms,
                     StoreError* error) {
    Statement stmt(db,
        "UPDATE loops SET next_run_at_ms=?,updated_at_ms=? WHERE id=?;", error);
    if (!stmt || !bind_optional_i64(stmt.get(), 1, next) ||
        !bind_i64(stmt.get(), 2, now_ms) || !bind_text(stmt.get(), 3, loop_id) ||
        sqlite3_step(stmt.get()) != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db, "advance LOOP failed"));
        return false;
    }
    return true;
}

} // namespace

LoopStore::LoopStore(std::filesystem::path database_path)
    : db_path_(std::move(database_path)) {}

LoopStore::~LoopStore() {
    std::lock_guard<std::mutex> lock(mu_);
    if (db_.get()) db_.reset();
}

std::filesystem::path LoopStore::default_database_path() {
    return compatible_generated_path(path_from_utf8(get_acecode_dir()), "scheduled-loops.sqlite3");
}

bool LoopStore::initialize(StoreError* error) {
    std::lock_guard<std::mutex> lock(mu_);
    if (db_.get()) return true;
    std::error_code ec;
    std::filesystem::create_directories(db_path_.parent_path(), ec);
    if (ec) {
        set_error(error, "IO_ERROR", "failed to create LOOP database directory: " + ec.message());
        return false;
    }
    platform::UniqueSqlite db;
    const std::string path = path_to_utf8(db_path_);
    if (sqlite3_open_v2(path.c_str(), db.put(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db.get(), "open LOOP database failed"));
        return false;
    }
    sqlite3_busy_timeout(db.get(), 5000);
    const char* schema =
        "PRAGMA foreign_keys=ON;"
        "PRAGMA journal_mode=WAL;"
        "BEGIN IMMEDIATE;"
        "CREATE TABLE IF NOT EXISTS loop_schema_migrations("
        "version INTEGER PRIMARY KEY,applied_at_ms INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS loops("
        "id TEXT PRIMARY KEY,name TEXT NOT NULL,prompt TEXT NOT NULL,"
        "workspace_hash TEXT NOT NULL DEFAULT '',workspace_cwd TEXT NOT NULL DEFAULT '',"
        "model_name TEXT NOT NULL,permission_mode TEXT NOT NULL,"
        "use_worktree INTEGER NOT NULL DEFAULT 0,"
        "schedule_json TEXT NOT NULL,schedule_expr TEXT NOT NULL,"
        "next_run_at_ms INTEGER NULL,enabled INTEGER NOT NULL DEFAULT 1,"
        "created_at_ms INTEGER NOT NULL,updated_at_ms INTEGER NOT NULL,"
        "auto_archive_old_sessions INTEGER NOT NULL DEFAULT 0,"
        "auto_delete_old_sessions INTEGER NOT NULL DEFAULT 0,"
        "keep_recent_sessions INTEGER NOT NULL DEFAULT 3,"
        "catch_up_missed INTEGER NOT NULL DEFAULT 1);"
        "CREATE INDEX IF NOT EXISTS loops_next_idx ON loops(enabled,next_run_at_ms);";
    if (!exec_sql(db.get(), schema, error) ||
        !exec_sql(db.get(), kCreateLoopRuns, error)) return false;
    bool has_run_workspace = false;
    if (!table_has_column(db.get(), "loop_runs", "workspace_cwd", has_run_workspace, error) ||
        (!has_run_workspace && !exec_sql(db.get(), "ALTER TABLE loop_runs ADD COLUMN workspace_cwd TEXT;", error))) {
        return false;
    }
    bool has_use_worktree = false;
    if (!table_has_column(db.get(), "loops", "use_worktree", has_use_worktree, error)) {
        return false;
    }
    if (!has_use_worktree &&
        !exec_sql(db.get(),
                  "ALTER TABLE loops ADD COLUMN use_worktree INTEGER NOT NULL DEFAULT 1;",
                  error)) {
        return false;
    }
    // v3:loop_runs.workspace_touched(换行分隔的路径列表,写边界事后检测)。
    bool has_workspace_touched = false;
    if (!table_has_column(db.get(), "loop_runs", "workspace_touched", has_workspace_touched,
                          error)) {
        return false;
    }
    if (!has_workspace_touched &&
        !exec_sql(db.get(),
                  "ALTER TABLE loop_runs ADD COLUMN workspace_touched TEXT NOT NULL DEFAULT '';",
                  error)) {
        return false;
    }
    // v4:旧会话自动归档 / 删除开关与保留个数,老库默认都关、保留 3 个。
    for (const auto& [column, ddl] : {
             std::pair<const char*, const char*>{
                 "auto_archive_old_sessions",
                 "ALTER TABLE loops ADD COLUMN auto_archive_old_sessions INTEGER NOT NULL DEFAULT 0;"},
             std::pair<const char*, const char*>{
                 "auto_delete_old_sessions",
                 "ALTER TABLE loops ADD COLUMN auto_delete_old_sessions INTEGER NOT NULL DEFAULT 0;"},
             std::pair<const char*, const char*>{
                 "keep_recent_sessions",
                 "ALTER TABLE loops ADD COLUMN keep_recent_sessions INTEGER NOT NULL DEFAULT 3;"}}) {
        bool has_column = false;
        if (!table_has_column(db.get(), "loops", column, has_column, error)) return false;
        if (!has_column && !exec_sql(db.get(), ddl, error)) return false;
    }

    // v6 keeps timestamp uniqueness for scheduled occurrences only.
    bool has_manual_flag = false;
    if (!table_has_column(db.get(), "loop_runs", "is_manual", has_manual_flag, error)) return false;
    if (!has_manual_flag) {
        constexpr const char* copy_runs =
            "INSERT INTO loop_runs(rowid,id,loop_id,scheduled_at_ms,started_at_ms,finished_at_ms,"
            "status,reason,missed_count,session_id,worktree_path,worktree_branch,owner_id,"
            "workspace_touched,workspace_cwd) "
            "SELECT rowid,id,loop_id,scheduled_at_ms,started_at_ms,finished_at_ms,"
            "status,reason,missed_count,session_id,worktree_path,worktree_branch,owner_id,"
            "workspace_touched,workspace_cwd FROM loop_runs_before_manual;"
            "DROP TABLE loop_runs_before_manual;";
        if (!exec_sql(db.get(), "ALTER TABLE loop_runs RENAME TO loop_runs_before_manual;", error) ||
            !exec_sql(db.get(), kCreateLoopRuns, error) ||
            !exec_sql(db.get(), copy_runs, error)) return false;
    }
    // v7:loop_runs.last_activity_at_ms(运行中最近一次会话事件的时间,用来判断卡住)。
    // 只加可空列,旧版本 daemon 按列名读写,与新版本共用同一个库不受影响。
    bool has_last_activity = false;
    if (!table_has_column(db.get(), "loop_runs", "last_activity_at_ms", has_last_activity, error) ||
        (!has_last_activity &&
         !exec_sql(db.get(), "ALTER TABLE loop_runs ADD COLUMN last_activity_at_ms INTEGER NULL;",
                   error))) {
        return false;
    }
    // v8:loops.catch_up_missed(错过后补跑一次),老任务默认打开。旧版本 daemon 按列名读写,
    // 不认识这一列,照旧只记错过。
    bool has_catch_up = false;
    if (!table_has_column(db.get(), "loops", "catch_up_missed", has_catch_up, error) ||
        (!has_catch_up &&
         !exec_sql(db.get(), "ALTER TABLE loops ADD COLUMN catch_up_missed INTEGER NOT NULL DEFAULT 1;",
                   error))) {
        return false;
    }
    // v9:loop_runs.session_settled(会话已归档或删掉,清理旧会话时不再看它)。可空列,旧版本
    // daemon 不认识、不影响共用;老记录读作没处理过,第一次清理时补上。
    bool has_session_settled = false;
    if (!table_has_column(db.get(), "loop_runs", "session_settled", has_session_settled, error) ||
        (!has_session_settled &&
         !exec_sql(db.get(), "ALTER TABLE loop_runs ADD COLUMN session_settled INTEGER NULL;", error))) {
        return false;
    }
    constexpr const char* run_indexes =
        "CREATE INDEX IF NOT EXISTS loop_runs_loop_idx ON loop_runs(loop_id,scheduled_at_ms DESC);"
        "CREATE INDEX IF NOT EXISTS loop_runs_active_idx ON loop_runs(status,owner_id);"
        "CREATE UNIQUE INDEX IF NOT EXISTS loop_runs_automatic_idx "
        "ON loop_runs(loop_id,scheduled_at_ms) WHERE is_manual=0;";
    if (!exec_sql(db.get(), run_indexes, error)) return false;

    Statement migration(db.get(),
        "INSERT OR IGNORE INTO loop_schema_migrations(version,applied_at_ms) VALUES(?,?);", error);
    if (!migration || !bind_i64(migration.get(), 1, kSchemaVersion) ||
        !bind_i64(migration.get(), 2, 0) || sqlite3_step(migration.get()) != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db.get(), "record LOOP schema failed"));
        return false;
    }
    if (!exec_sql(db.get(), "COMMIT;", error)) return false;
    db_ = std::move(db);
    return true;
}

bool LoopStore::available() const {
    std::lock_guard<std::mutex> lock(mu_);
    return db_.get() != nullptr;
}

bool LoopStore::ensure_available(StoreError* error) const {
    if (db_.get()) return true;
    set_error(error, "STORE_UNAVAILABLE", "LOOP database is not initialized");
    return false;
}

bool LoopStore::begin_locked(StoreError* error) const {
    return exec_sql(db_.get(), "BEGIN IMMEDIATE;", error);
}

bool LoopStore::commit_locked(StoreError* error) const {
    return exec_sql(db_.get(), "COMMIT;", error);
}

void LoopStore::rollback_locked() const {
    StoreError ignored;
    exec_sql(db_.get(), "ROLLBACK;", &ignored);
}

std::vector<LoopDefinition> LoopStore::list_loops_locked(StoreError* error, int limit) const {
    std::vector<LoopDefinition> result;
    const std::string sql = std::string("SELECT ") + kLoopSelectColumns +
        " FROM loops ORDER BY created_at_ms DESC,id LIMIT ?;"; // 负数 = 不限
    Statement stmt(db_.get(), sql.c_str(), error);
    if (!stmt || !bind_i64(stmt.get(), 1, limit > 0 ? limit : -1)) return result;
    int rc = SQLITE_ROW;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        auto value = loop_from_row(stmt.get(), error);
        if (value.id.empty()) return {};
        result.push_back(std::move(value));
    }
    if (rc != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "list LOOP failed"));
        return {};
    }
    return result;
}

std::vector<LoopDefinition> LoopStore::list_loops(StoreError* error) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error)) return {};
    return list_loops_locked(error);
}

LoopOverviewPage LoopStore::list_overviews_locked(int limit, StoreError& failure) const {
    LoopOverviewPage page;
    if (!ensure_available(&failure)) return page;
    auto loops = list_loops_locked(&failure, limit);
    if (!failure.code.empty()) return page;
    page.total = loops.size();
    if (limit > 0 && loops.size() == static_cast<std::size_t>(limit)) {
        Statement count(db_.get(), "SELECT COUNT(*) FROM loops;", &failure);
        if (!count || sqlite3_step(count.get()) != SQLITE_ROW) return page;
        page.total = static_cast<std::size_t>(sqlite3_column_int64(count.get(), 0));
    }
    // 每个任务只取最近一次运行,同一条语句反复用。
    Statement latest(db_.get(), kSelectRunsOfLoop, &failure);
    if (!latest || sqlite3_bind_int(latest.get(), 2, 1) != SQLITE_OK) return page;
    for (auto& loop : loops) {
        sqlite3_reset(latest.get());
        LoopOverview item;
        const int rc = bind_text(latest.get(), 1, loop.id) ? sqlite3_step(latest.get()) : SQLITE_ERROR;
        if (rc == SQLITE_ROW) {
            item.latest_run = run_from_row(latest.get());
        } else if (rc != SQLITE_DONE) {
            set_error(&failure, "SQLITE_ERROR", sqlite_message(db_.get(), "read latest LOOP run failed"));
            return page;
        }
        item.loop = std::move(loop);
        page.items.push_back(std::move(item));
    }
    return page;
}

LoopOverviewPage LoopStore::list_overviews(int limit, StoreError* error) const {
    std::lock_guard<std::mutex> lock(mu_);
    StoreError failure;
    auto page = list_overviews_locked(limit, failure);
    if (failure.code.empty()) return page;
    if (error) *error = failure;
    return {};
}

std::map<std::string, std::string> LoopStore::loop_names(StoreError* error) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::map<std::string, std::string> names;
    if (!ensure_available(error)) return names;
    Statement stmt(db_.get(), "SELECT id,name FROM loops;", error);
    while (stmt && sqlite3_step(stmt.get()) == SQLITE_ROW) {
        names.emplace(column_text(stmt.get(), 0), column_text(stmt.get(), 1));
    }
    return names;
}

std::optional<LoopDefinition> LoopStore::get_loop_locked(const std::string& id,
                                                         StoreError* error) const {
    const std::string sql = std::string("SELECT ") + kLoopSelectColumns +
        " FROM loops WHERE id=?;";
    Statement stmt(db_.get(), sql.c_str(), error);
    if (!stmt || !bind_text(stmt.get(), 1, id)) return std::nullopt;
    const int rc = sqlite3_step(stmt.get());
    if (rc == SQLITE_DONE) return std::nullopt;
    if (rc != SQLITE_ROW) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "read LOOP failed"));
        return std::nullopt;
    }
    auto value = loop_from_row(stmt.get(), error);
    return value.id.empty() ? std::nullopt : std::optional<LoopDefinition>(std::move(value));
}

std::optional<LoopDefinition> LoopStore::get_loop(const std::string& id,
                                                  StoreError* error) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error)) return std::nullopt;
    return get_loop_locked(id, error);
}

std::optional<LoopDefinition> LoopStore::create_loop(LoopDefinition value,
                                                     std::int64_t now_ms,
                                                     StoreError* error) {
    normalize_loop_definition(value);
    ValidationError validation;
    ScheduleCompilation compiled;
    if (!validate_loop_definition(value, &validation) ||
        !compile_schedule(value.schedule, now_ms, compiled, &validation)) {
        set_error(error, validation.code, validation.message);
        return std::nullopt;
    }
    value.id = value.id.empty() ? generate_uuid() : value.id;
    value.schedule_expr = compiled.expression;
    value.next_run_at_ms = value.enabled ? compiled.next_run_at_ms : std::nullopt;
    value.created_at_ms = now_ms;
    value.updated_at_ms = now_ms;

    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error) || !begin_locked(error)) return std::nullopt;
    Statement stmt(db_.get(),
        "INSERT INTO loops(id,name,prompt,workspace_hash,workspace_cwd,model_name,"
        "permission_mode,use_worktree,schedule_json,schedule_expr,next_run_at_ms,enabled,"
        "created_at_ms,updated_at_ms,auto_archive_old_sessions,auto_delete_old_sessions,"
        "keep_recent_sessions,catch_up_missed) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?);", error);
    if (!stmt || !bind_loop_write(stmt.get(), value, true) ||
        sqlite3_step(stmt.get()) != SQLITE_DONE || !commit_locked(error)) {
        if (sqlite3_get_autocommit(db_.get()) == 0) rollback_locked();
        if (error && error->code.empty()) set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "create LOOP failed"));
        return std::nullopt;
    }
    return value;
}

std::optional<LoopDefinition> LoopStore::update_loop(const std::string& id,
                                                     LoopDefinition value,
                                                     std::int64_t now_ms,
                                                     StoreError* error) {
    normalize_loop_definition(value);
    ValidationError validation;
    ScheduleCompilation compiled;
    if (!validate_loop_definition(value, &validation) ||
        !compile_schedule(value.schedule, now_ms, compiled, &validation)) {
        set_error(error, validation.code, validation.message);
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error) || !begin_locked(error)) return std::nullopt;
    auto previous = get_loop_locked(id, error);
    if (!previous) {
        rollback_locked();
        if (!error || error->code.empty()) set_error(error, "NOT_FOUND", "LOOP not found");
        return std::nullopt;
    }
    value.id = id;
    value.created_at_ms = previous->created_at_ms;
    value.updated_at_ms = now_ms;
    value.schedule_expr = compiled.expression;
    value.next_run_at_ms = value.enabled ? compiled.next_run_at_ms : std::nullopt;
    Statement stmt(db_.get(),
        "UPDATE loops SET name=?,prompt=?,workspace_hash=?,workspace_cwd=?,model_name=?,"
        "permission_mode=?,use_worktree=?,schedule_json=?,schedule_expr=?,next_run_at_ms=?,"
        "enabled=?,created_at_ms=?,updated_at_ms=?,auto_archive_old_sessions=?,"
        "auto_delete_old_sessions=?,keep_recent_sessions=?,catch_up_missed=? WHERE id=?;", error);
    if (!stmt || !bind_loop_write(stmt.get(), value, false) ||
        !bind_text(stmt.get(), kLoopUpdateIdParam, id) || sqlite3_step(stmt.get()) != SQLITE_DONE ||
        !commit_locked(error)) {
        if (sqlite3_get_autocommit(db_.get()) == 0) rollback_locked();
        if (error && error->code.empty()) set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "update LOOP failed"));
        return std::nullopt;
    }
    return value;
}

std::optional<LoopDefinition> LoopStore::set_loop_enabled(const std::string& id,
                                                          bool enabled,
                                                          std::int64_t now_ms,
                                                          StoreError* error) {
    auto current = get_loop(id, error);
    if (!current) {
        if (!error || error->code.empty()) set_error(error, "NOT_FOUND", "LOOP not found");
        return std::nullopt;
    }
    current->enabled = enabled;
    return update_loop(id, *current, now_ms, error);
}

bool LoopStore::delete_loop(const std::string& id, StoreError* error) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error)) return false;
    Statement stmt(db_.get(), "DELETE FROM loops WHERE id=?;", error);
    if (!stmt || !bind_text(stmt.get(), 1, id) || sqlite3_step(stmt.get()) != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "delete LOOP failed"));
        return false;
    }
    if (sqlite3_changes(db_.get()) == 0) {
        set_error(error, "NOT_FOUND", "LOOP not found");
        return false;
    }
    return true;
}

std::vector<LoopRun> LoopStore::list_runs(const std::string& loop_id,
                                          int limit,
                                          StoreError* error) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<LoopRun> result;
    if (!ensure_available(error)) return result;
    limit = std::clamp(limit, 1, 500);
    Statement stmt(db_.get(), kSelectRunsOfLoop, error);
    if (!stmt || !bind_text(stmt.get(), 1, loop_id) ||
        sqlite3_bind_int(stmt.get(), 2, limit) != SQLITE_OK) return result;
    int rc = SQLITE_ROW;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) result.push_back(run_from_row(stmt.get()));
    if (rc != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "list LOOP runs failed"));
        return {};
    }
    return result;
}

std::map<std::string, LoopRun> LoopStore::get_runs(const std::vector<std::string>& run_ids,
                                                   StoreError* error) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::map<std::string, LoopRun> result;
    if (run_ids.empty() || !ensure_available(error)) return result;
    Statement stmt(db_.get(),
        "SELECT id,loop_id,scheduled_at_ms,started_at_ms,finished_at_ms,status,reason,"
        "missed_count,session_id,worktree_path,worktree_branch,owner_id,workspace_touched,"
        "last_activity_at_ms FROM loop_runs WHERE id=?;", error);
    if (!stmt) return result;
    for (const auto& id : run_ids) {
        if (id.empty() || result.count(id)) continue;
        sqlite3_reset(stmt.get());
        if (!bind_text(stmt.get(), 1, id)) return result;
        const int rc = sqlite3_step(stmt.get());
        if (rc == SQLITE_ROW) {
            result.emplace(id, run_from_row(stmt.get()));
        } else if (rc != SQLITE_DONE) {
            set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "read LOOP runs failed"));
            return result;
        }
    }
    return result;
}

std::vector<LoopRunSession> LoopStore::list_run_sessions(const std::string& loop_id,
                                                        StoreError* error,
                                                        bool unsettled_only) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<LoopRunSession> result;
    if (!ensure_available(error)) return result;
    Statement stmt(db_.get(),
        "SELECT session_id,workspace_cwd,id,finished_at_ms IS NOT NULL FROM loop_runs "
        "WHERE loop_id=? AND session_id<>'' AND (?=0 OR session_settled IS NULL) "
        "ORDER BY scheduled_at_ms DESC,rowid DESC;", error);
    if (!stmt || !bind_text(stmt.get(), 1, loop_id) ||
        sqlite3_bind_int(stmt.get(), 2, unsettled_only ? 1 : 0) != SQLITE_OK) return result;
    int rc = SQLITE_ROW;
    std::unordered_set<std::string> seen;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        auto id = column_text(stmt.get(), 0);
        if (!seen.insert(id).second) continue;
        std::optional<std::string> cwd;
        if (sqlite3_column_type(stmt.get(), 1) != SQLITE_NULL) cwd = column_text(stmt.get(), 1);
        result.push_back({std::move(id), std::move(cwd), column_text(stmt.get(), 2),
                          sqlite3_column_int(stmt.get(), 3) != 0});
    }
    if (rc != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "list LOOP sessions failed"));
        return {};
    }
    return result;
}

bool LoopStore::settle_run_sessions(const std::vector<std::string>& run_ids, StoreError* error) {
    if (run_ids.empty()) return true;
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error) || !begin_locked(error)) return false;
    Statement stmt(db_.get(), "UPDATE loop_runs SET session_settled=1 WHERE id=?;", error);
    bool ok = static_cast<bool>(stmt);
    for (std::size_t i = 0; ok && i < run_ids.size(); ++i) {
        sqlite3_reset(stmt.get());
        ok = bind_text(stmt.get(), 1, run_ids[i]) && sqlite3_step(stmt.get()) == SQLITE_DONE;
    }
    if (ok && commit_locked(error)) return true;
    set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "settle LOOP sessions failed"));
    if (sqlite3_get_autocommit(db_.get()) == 0) rollback_locked();
    return false;
}

std::optional<std::int64_t> LoopStore::earliest_next_run_at(StoreError* error) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error)) return std::nullopt;
    Statement stmt(db_.get(),
        "SELECT MIN(next_run_at_ms) FROM loops WHERE enabled=1 AND next_run_at_ms IS NOT NULL;", error);
    if (!stmt || sqlite3_step(stmt.get()) != SQLITE_ROW) return std::nullopt;
    return column_optional_i64(stmt.get(), 0);
}

bool LoopStore::record_offline_missed(std::int64_t now_ms,
                                      const std::string& owner_id,
                                      StoreError* error) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error) || !begin_locked(error)) return false;
    auto loops = list_loops_locked(error);
    if (error && !error->code.empty()) { rollback_locked(); return false; }
    for (auto& loop : loops) {
        // 打开「错过后补跑」的任务不在这里记错过,由 claim_due 把已过的到点合并成一次运行。
        if (!loop.enabled || loop.catch_up_missed || !loop.next_run_at_ms ||
            *loop.next_run_at_ms >= now_ms) continue;
        auto advanced = advance_missed_occurrences(loop.schedule, *loop.next_run_at_ms, now_ms);
        if (advanced.missed_count <= 0 || !advanced.last_missed_at_ms) continue;
        LoopRun run;
        run.id = generate_uuid();
        run.loop_id = loop.id;
        run.scheduled_at_ms = *advanced.last_missed_at_ms;
        run.finished_at_ms = now_ms;
        run.status = RunStatus::Missed;
        run.reason = "daemon_offline";
        run.missed_count = advanced.missed_count;
        run.owner_id = owner_id;
        if (!insert_run(db_.get(), run, error) ||
            !update_next_run(db_.get(), loop.id, advanced.next_run_at_ms, now_ms, error)) {
            rollback_locked();
            return false;
        }
        // 排查「到点没跑」时要能看出是哪次、晚了多少被记成错过(now_ms 已扣掉宽限)。
        LOG_WARN("[loop] loop " + loop.id + " missed " + std::to_string(advanced.missed_count) +
                 " occurrence(s); latest due at " + std::to_string(run.scheduled_at_ms) +
                 ", counted as missed at cutoff " + std::to_string(now_ms));
    }
    return commit_locked(error);
}

ClaimResult LoopStore::claim_due(std::int64_t now_ms,
                                 const std::string& owner_id,
                                 StoreError* error) {
    std::lock_guard<std::mutex> lock(mu_);
    ClaimResult result;
    if (!ensure_available(error) || !begin_locked(error)) return result;
    const std::string sql = std::string("SELECT ") + kLoopSelectColumns +
        " FROM loops WHERE enabled=1 AND next_run_at_ms IS NOT NULL "
        "AND next_run_at_ms<=? ORDER BY next_run_at_ms,id LIMIT 1;";
    Statement stmt(db_.get(), sql.c_str(), error);
    if (!stmt || !bind_i64(stmt.get(), 1, now_ms)) { rollback_locked(); return result; }
    const int rc = sqlite3_step(stmt.get());
    if (rc == SQLITE_DONE) {
        if (!commit_locked(error)) rollback_locked();
        return result;
    }
    if (rc != SQLITE_ROW) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "select due LOOP failed"));
        rollback_locked();
        return result;
    }
    LoopDefinition loop = loop_from_row(stmt.get(), error);
    if (loop.id.empty() || !loop.next_run_at_ms) { rollback_locked(); return result; }
    std::int64_t scheduled_at = *loop.next_run_at_ms;
    std::int64_t merged_count = 1;
    auto next = next_occurrence_ms(loop.schedule, scheduled_at);
    // 错过后补跑:到现在为止已过的到点(休眠、离线、daemon 没开)合并成这一次,按最近
    // 错过的那次时间运行,下次时间直接跳到将来。必须在领取的同一个事务里合并:只推进
    // 一次的话,每分钟的任务睡一夜醒来会被逐次领取、连跑几百次。准点领取时只有一次。
    if (loop.catch_up_missed) {
        const auto merged = advance_missed_occurrences(loop.schedule, scheduled_at, now_ms);
        if (merged.missed_count > 0 && merged.last_missed_at_ms) {
            scheduled_at = *merged.last_missed_at_ms;
            merged_count = merged.missed_count;
            next = merged.next_run_at_ms;
        }
    }

    // 到点就运行:同一任务上一次还没结束、或同工作区别的任务正在运行,都不再
    // 记为错过(workspace_busy 只会出现在旧版本写下的历史记录里)。
    LoopRun run;
    run.id = generate_uuid();
    run.loop_id = loop.id;
    run.scheduled_at_ms = scheduled_at;
    run.missed_count = merged_count;
    run.owner_id = owner_id;
    run.started_at_ms = now_ms;
    run.status = RunStatus::Running;
    result.disposition = ClaimDisposition::Claimed;
    if (!insert_run(db_.get(), run, error) ||
        !update_next_run(db_.get(), loop.id, next, now_ms, error) ||
        !commit_locked(error)) {
        if (sqlite3_get_autocommit(db_.get()) == 0) rollback_locked();
        result = {};
        return result;
    }
    if (merged_count > 1) {
        LOG_INFO("[loop] loop " + loop.id + " catches up " + std::to_string(merged_count) +
                 " missed occurrence(s) with one run scheduled at " + std::to_string(scheduled_at));
    }
    loop.next_run_at_ms = next;
    result.loop = std::move(loop);
    result.run = std::move(run);
    return result;
}

ClaimResult LoopStore::claim_now(const std::string& id, std::int64_t now_ms,
                                 const std::string& owner_id, StoreError* error) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error) || !begin_locked(error)) return {};
    auto loop = get_loop_locked(id, error);
    if (!loop) {
        if (!error || error->code.empty()) set_error(error, "NOT_FOUND", "LOOP not found");
        rollback_locked();
        return {};
    }
    LoopRun run;
    run.id = generate_uuid();
    run.loop_id = id;
    run.scheduled_at_ms = now_ms;
    run.started_at_ms = now_ms;
    run.status = RunStatus::Running;
    run.owner_id = owner_id;
    if (!insert_run(db_.get(), run, error, RunTrigger::Manual) || !commit_locked(error)) {
        if (sqlite3_get_autocommit(db_.get()) == 0) rollback_locked();
        return {};
    }
    return {ClaimDisposition::Claimed, std::move(loop), std::move(run)};
}

bool LoopStore::update_run_state(const std::string& run_id,
                                 RunStatus status,
                                 std::int64_t now_ms,
                                 const std::string& reason,
                                 const std::string& session_id,
                                 const std::string& worktree_path,
                                 const std::string& worktree_branch,
                                 StoreError* error) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error)) return false;
    Statement stmt(db_.get(),
        "UPDATE loop_runs SET status=?,reason=?,"
        "finished_at_ms=CASE WHEN ? THEN ? ELSE NULL END,"
        "session_id=CASE WHEN ?<>'' THEN ? ELSE session_id END,"
        "worktree_path=CASE WHEN ?<>'' THEN ? ELSE worktree_path END,"
        "worktree_branch=CASE WHEN ?<>'' THEN ? ELSE worktree_branch END,"
        "last_activity_at_ms=? "
        "WHERE id=?;", error);
    if (!stmt) return false;
    const bool terminal = is_terminal(status);
    const bool bound = bind_text(stmt.get(), 1, to_string(status)) &&
        bind_text(stmt.get(), 2, reason) &&
        sqlite3_bind_int(stmt.get(), 3, terminal ? 1 : 0) == SQLITE_OK &&
        bind_i64(stmt.get(), 4, now_ms) &&
        bind_text(stmt.get(), 5, session_id) && bind_text(stmt.get(), 6, session_id) &&
        bind_text(stmt.get(), 7, worktree_path) && bind_text(stmt.get(), 8, worktree_path) &&
        bind_text(stmt.get(), 9, worktree_branch) && bind_text(stmt.get(), 10, worktree_branch) &&
        bind_i64(stmt.get(), 11, now_ms) &&
        bind_text(stmt.get(), 12, run_id);
    if (!bound || sqlite3_step(stmt.get()) != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "update LOOP run failed"));
        return false;
    }
    if (sqlite3_changes(db_.get()) == 0) {
        set_error(error, "NOT_FOUND", "LOOP run not found");
        return false;
    }
    return true;
}

bool LoopStore::set_run_workspace_touched(const std::string& run_id,
                                          const std::vector<std::string>& paths,
                                          StoreError* error) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error)) return false;
    std::string joined;
    for (const auto& path : paths) {
        if (path.empty()) continue;
        if (!joined.empty()) joined.push_back('\n');
        joined += path;
    }
    Statement stmt(db_.get(), "UPDATE loop_runs SET workspace_touched=? WHERE id=?;", error);
    if (!stmt) return false;
    if (!bind_text(stmt.get(), 1, joined) || !bind_text(stmt.get(), 2, run_id) ||
        sqlite3_step(stmt.get()) != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR",
                  sqlite_message(db_.get(), "update LOOP run workspace_touched failed"));
        return false;
    }
    if (sqlite3_changes(db_.get()) == 0) {
        set_error(error, "NOT_FOUND", "LOOP run not found");
        return false;
    }
    return true;
}

bool LoopStore::touch_run_activity(const std::string& run_id,
                                   std::int64_t now_ms,
                                   StoreError* error) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error)) return false;
    // 只刷新还没结束的运行:结束后才到的零星事件不能把记录改回「有活动」。
    Statement stmt(db_.get(),
        "UPDATE loop_runs SET last_activity_at_ms=? "
        "WHERE id=? AND status IN ('running','waiting_user');", error);
    if (!stmt || !bind_i64(stmt.get(), 1, now_ms) || !bind_text(stmt.get(), 2, run_id) ||
        sqlite3_step(stmt.get()) != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "touch LOOP run failed"));
        return false;
    }
    return true;
}

bool LoopStore::interrupt_owner_runs(const std::string& owner_id,
                                     std::int64_t now_ms,
                                     StoreError* error) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_available(error)) return false;
    Statement stmt(db_.get(),
        "UPDATE loop_runs SET status='failed',reason='daemon_interrupted',finished_at_ms=? "
        "WHERE owner_id=? AND status IN ('running','waiting_user');", error);
    if (!stmt || !bind_i64(stmt.get(), 1, now_ms) || !bind_text(stmt.get(), 2, owner_id) ||
        sqlite3_step(stmt.get()) != SQLITE_DONE) {
        set_error(error, "SQLITE_ERROR", sqlite_message(db_.get(), "interrupt LOOP runs failed"));
        return false;
    }
    return true;
}

} // namespace acecode::loop

#include "follow_up_prompt_service.hpp"

#include "environment/data_dir_migration.hpp"
#include "platform/unique_sqlite.hpp"
#include "utils/logger.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"

#include <sqlite3.h>

#include <condition_variable>
#include <filesystem>
#include <map>
#include <mutex>
#include <shared_mutex>

namespace acecode {
namespace {

using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

// 存盘只保留这么久;删掉的会话留下的行也靠它清掉。
constexpr std::int64_t kRetentionMs = 180LL * 24 * 60 * 60 * 1000;

std::int64_t now_unix_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

// 回合标识是「用户消息 id:完成时刻毫秒」,取后半段排先后。
std::int64_t completed_at_of(const std::string& completion_key) {
    const auto colon = completion_key.rfind(':');
    if (colon == std::string::npos) return 0;
    try {
        return std::stoll(completion_key.substr(colon + 1));
    } catch (...) {
        return 0;
    }
}

platform::UniqueSqlite open_store(const std::string& path, bool write) {
    platform::UniqueSqlite db;
    std::error_code ec;
    if (write) std::filesystem::create_directories(path_from_utf8(path).parent_path(), ec);
    if (ec || sqlite3_open_v2(path.c_str(), db.put(), write
        ? SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE : SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) return {};
    sqlite3_busy_timeout(db.get(), 250);
    if (write && sqlite3_exec(db.get(),
        "CREATE TABLE IF NOT EXISTS follow_up_prompts ("
        "session_id TEXT PRIMARY KEY, completion_key TEXT NOT NULL, completed_at INTEGER NOT NULL, "
        "prompt TEXT NOT NULL, saved_at INTEGER NOT NULL)",
        nullptr, nullptr, nullptr) != SQLITE_OK) return {};
    return db;
}

Statement prepare(sqlite3* db, const char* sql) {
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &raw, nullptr) != SQLITE_OK) raw = nullptr;
    return Statement(raw, sqlite3_finalize);
}

} // namespace

FollowUpPromptStore::FollowUpPromptStore(std::string path) : path_(std::move(path)) {}

std::optional<std::string> FollowUpPromptStore::find(const std::string& session_id,
                                                     const std::string& completion_key) const {
    if (path_.empty() || session_id.empty() || completion_key.empty()) return std::nullopt;
    std::error_code ec;
    if (!std::filesystem::exists(path_from_utf8(path_), ec)) return std::nullopt;
    auto db = open_store(path_, false);
    if (!db) return std::nullopt;
    auto stmt = prepare(db.get(), "SELECT prompt FROM follow_up_prompts WHERE session_id=? AND completion_key=?");
    if (!stmt) return std::nullopt;
    sqlite3_bind_text(stmt.get(), 1, session_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt.get(), 2, completion_key.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) return std::nullopt;
    const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0));
    return std::string(text ? text : "");
}

bool FollowUpPromptStore::save(const std::string& session_id, const std::string& completion_key,
                               const std::string& prompt, std::int64_t now_ms) const {
    if (path_.empty() || session_id.empty() || completion_key.empty()) return false;
    // 数据目录迁移期间不写(迁移完成前关着共享写闸门)。
    std::shared_lock<std::shared_mutex> migration(environment::data_dir_write_mutex(), std::try_to_lock);
    if (!migration.owns_lock() || environment::data_dir_writes_blocked()) return false;
    auto db = open_store(path_, true);
    if (!db) return false;
    auto stmt = prepare(db.get(),
        "INSERT INTO follow_up_prompts(session_id,completion_key,completed_at,prompt,saved_at) VALUES(?,?,?,?,?) "
        "ON CONFLICT(session_id) DO UPDATE SET completion_key=excluded.completion_key,"
        "completed_at=excluded.completed_at,prompt=excluded.prompt,saved_at=excluded.saved_at "
        "WHERE excluded.completed_at>=follow_up_prompts.completed_at");
    if (!stmt) return false;
    sqlite3_bind_text(stmt.get(), 1, session_id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt.get(), 2, completion_key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt.get(), 3, completed_at_of(completion_key));
    sqlite3_bind_text(stmt.get(), 4, prompt.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt.get(), 5, now_ms);
    if (sqlite3_step(stmt.get()) != SQLITE_DONE) return false;
    if (auto prune = prepare(db.get(), "DELETE FROM follow_up_prompts WHERE saved_at<?")) {
        sqlite3_bind_int64(prune.get(), 1, now_ms - kRetentionMs);
        sqlite3_step(prune.get());
    }
    return true;
}

std::string follow_up_prompt_store_path() {
    return path_to_utf8(path_from_utf8(get_acecode_dir()) / "follow-up-prompts.sqlite3");
}

struct FollowUpPromptService::State {
    explicit State(std::string path) : store(std::move(path)) {}
    FollowUpPromptStore store;
    Generator generator;
    std::mutex mu;
    std::condition_variable cv;
    // 正在生成的会话 → 生成期间是否又有回合结束(完成后要按最新回合再看一次)。
    std::map<std::string, bool> running;
    std::shared_ptr<std::atomic<bool>> stopping = std::make_shared<std::atomic<bool>>(false);
};

namespace {

void generate_once(FollowUpPromptService::State& state, const FollowUpGenerationRequest& request) {
    const auto context = read_follow_up_context(request.transcript_path);
    if (!context || context->channel_input || !request.config) return;
    if (state.store.find(request.session_id, context->completion_key)) return; // 这一回合已经生成过
    if (state.stopping->load()) return;
    const auto prompt = state.generator(*request.config, request.model_name, *context, state.stopping);
    if (!prompt || state.stopping->load()) return;
    // 生成期间用户又发了消息:这一回合的预测已经用不上,不存。
    const auto latest = read_follow_up_context(request.transcript_path);
    if (!latest || latest->completion_key != context->completion_key) return;
    state.store.save(request.session_id, context->completion_key, *prompt, now_unix_ms());
}

} // namespace

FollowUpPromptService::FollowUpPromptService(std::string store_path, Generator generator)
    : state_(std::make_shared<State>(std::move(store_path))) {
    state_->generator = generator ? std::move(generator)
        : Generator([](const AppConfig& config, const std::string& model, const FollowUpContext& context,
                       std::shared_ptr<const std::atomic<bool>> stop) {
              return generate_session_follow_up_prompt(config, model, context, std::move(stop));
          });
}

FollowUpPromptService::~FollowUpPromptService() { shutdown(); }

void FollowUpPromptService::start(FollowUpGenerationRequest request) {
    const std::string session_id = request.session_id;
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        if (state_->stopping->load() || session_id.empty()) return;
        const auto [it, inserted] = state_->running.try_emplace(session_id, false);
        if (!inserted) {
            it->second = true;
            return;
        }
    }
    bool spawned = false;
    try {
        spawned = threads_.spawn([state = state_, request = std::move(request)]() {
            for (;;) {
                try {
                    generate_once(*state, request);
                } catch (const std::exception& e) {
                    LOG_WARN(std::string("[follow-up] generation failed: ") + e.what());
                } catch (...) {
                    LOG_WARN("[follow-up] generation failed");
                }
                std::lock_guard<std::mutex> lock(state->mu);
                const auto it = state->running.find(request.session_id);
                if (it != state->running.end() && it->second && !state->stopping->load()) {
                    it->second = false;
                    continue;
                }
                state->running.erase(request.session_id);
                break;
            }
            state->cv.notify_all();
        });
    } catch (...) {
        spawned = false;
    }
    if (spawned) return;
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        state_->running.erase(session_id);
    }
    state_->cv.notify_all();
}

std::string FollowUpPromptService::lookup(const std::string& session_id,
                                          const std::string& completion_key,
                                          std::chrono::milliseconds wait) {
    {
        std::unique_lock<std::mutex> lock(state_->mu);
        state_->cv.wait_for(lock, wait, [state = state_.get(), &session_id] {
            return state->stopping->load() || state->running.count(session_id) == 0;
        });
    }
    return state_->store.find(session_id, completion_key).value_or("");
}

void FollowUpPromptService::shutdown() {
    state_->stopping->store(true);
    state_->cv.notify_all();
    threads_.shutdown();
}

} // namespace acecode

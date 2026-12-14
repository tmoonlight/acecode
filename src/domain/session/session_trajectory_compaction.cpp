#include "session_trajectory_compaction.hpp"

#include "session_trajectory.hpp"
#include "session_trajectory_lines.hpp"
#include "session_trajectory_requests.hpp"
#include "session_writer_lease.hpp"
#include "platform/process/unique_resources.hpp"
#include "utils/append_file.hpp"
#include "utils/atomic_file.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string_view>
#include <utility>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#endif

namespace fs = std::filesystem;

namespace acecode {
namespace {

using Status = TrajectoryCompactionResult::Status;

bool stop_requested(const TrajectoryStopCheck& should_stop) {
    return should_stop && should_stop();
}

std::string dump_text(const nlohmann::json& value) {
    return value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

bool parse_request(std::string_view line, SessionTrajectoryRecord* record) {
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    // 绝大多数行不是请求,先用子串筛掉,不必逐行解析。
    if (line.find("\"model_request\"") == std::string_view::npos) return false;
    const auto parsed =
        nlohmann::json::parse(line.begin(), line.end(), nullptr, false);
    return !parsed.is_discarded() &&
           session_trajectory_record_from_json(parsed, record) &&
           TrajectoryRequestHydrator::is_request(*record);
}

bool is_legacy_request(const SessionTrajectoryRecord& record) {
    const auto& payload = record.payload;
    if (TrajectoryRequestHydrator::is_encoded(payload)) return false;
    const auto messages = payload.find("messages");
    const auto tools = payload.find("tools");
    return (messages != payload.end() && messages->is_array() &&
            !messages->empty()) ||
           (tools != payload.end() && tools->is_array() && !tools->empty());
}

enum class Probe { Legacy, Compact, Stopped, Unreadable };

// 找到第一条旧格式请求就返回。旧文件里它通常在开头几行。
Probe probe(const std::string& path, const TrajectoryStopCheck& should_stop) {
    TrajectoryLineReader input(path);
    if (!input.valid()) return Probe::Unreadable;
    std::string line;
    bool terminated = true;
    while (input.next(line, &terminated)) {
        if (stop_requested(should_stop)) return Probe::Stopped;
        SessionTrajectoryRecord record;
        if (parse_request(line, &record) && is_legacy_request(record)) {
            return Probe::Legacy;
        }
    }
    return input.failed() ? Probe::Unreadable : Probe::Compact;
}

enum class Rewrite { Done, Stopped, Failed, Unsupported };

// 把 input 逐行写进 output:请求记录先还原成全量再用一个全新的编码器重新编码,
// 其余各行原样照抄。
Rewrite rewrite(TrajectoryLineReader& input, AppendFile& output,
                const TrajectoryStopCheck& should_stop) {
    TrajectoryRequestHydrator hydrator;
    TrajectoryRequestEncoder encoder;
    std::vector<std::string> messages;
    std::string line;
    bool terminated = true;
    while (input.next(line, &terminated)) {
        if (stop_requested(should_stop)) return Rewrite::Stopped;
        SessionTrajectoryRecord record;
        if (parse_request(line, &record)) {
            hydrator.consume(record);
            const auto& snapshot = hydrator.current();
            // 还原不全的请求(引用的内容找不到)重新编码会把占位内容当成真的
            // 写进去,这种文件不动。
            if (snapshot.incomplete) return Rewrite::Unsupported;
            messages.clear();
            messages.reserve(snapshot.messages.size());
            for (const auto& message : snapshot.messages) {
                // 编码只认对象形式的消息;别的形状照搬不了,整个文件不动。
                if (!message->is_object()) return Rewrite::Unsupported;
                messages.push_back(dump_text(*message));
            }
            const std::string tools =
                snapshot.tools ? dump_text(*snapshot.tools) : std::string{};
            auto prepared = encoder.prepare(
                TrajectoryRequestHydrator::strip_encoding(
                    std::move(record.payload)),
                messages, tools);
            record.payload = std::move(prepared.payload);
            encoder.commit(std::move(prepared), record.sequence);
            line = dump_text(session_trajectory_record_to_json(record));
        }
        if (terminated) line.push_back('\n');
        if (!output.append(line)) return Rewrite::Failed;
    }
    return input.failed() ? Rewrite::Failed : Rewrite::Done;
}

bool guarded(const TrajectoryCommitGuard& guard,
             const std::function<bool()>& commit) {
    return guard ? guard(commit) : commit();
}

void remove_quietly(const fs::path& path) {
    std::error_code ec;
    fs::remove(path, ec);
}

std::int64_t modified_ms(const fs::path& path) {
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    if (ec) return 0;
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        time.time_since_epoch()).count();
}

// 同一个数据目录同一时刻只让一个进程扫。内核文件锁,进程崩溃自动释放。
class SweepLock {
public:
    bool try_acquire(const fs::path& path) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        if (ec) return false;
#ifdef _WIN32
        platform::UniqueHandle handle(CreateFileW(
            path.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        OVERLAPPED offset{};
        if (!handle || !LockFileEx(handle.get(),
                LOCKFILE_FAIL_IMMEDIATELY | LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0,
                &offset)) {
            return false;
        }
#else
        platform::UniqueFd handle(
            ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600));
        if (!handle || ::flock(handle.get(), LOCK_EX | LOCK_NB) != 0) {
            return false;
        }
#endif
        handle_ = std::move(handle);
        return true;
    }

private:
#ifdef _WIN32
    platform::UniqueHandle handle_;
#else
    platform::UniqueFd handle_;
#endif
};

struct Candidate {
    std::string project_dir;
    std::string session_id;
    std::string key;
    std::uint64_t size = 0;
    std::int64_t modified = 0;
};

std::vector<Candidate> find_candidates(const fs::path& projects,
                                       const TrajectoryStopCheck& should_stop) {
    std::vector<Candidate> found;
    std::error_code ec;
    for (fs::directory_iterator project(projects, ec), end;
         !ec && project != end; project.increment(ec)) {
        if (stop_requested(should_stop)) break;
        std::error_code entry_ec;
        if (!project->is_directory(entry_ec) || entry_ec) continue;
        for (fs::directory_iterator session(project->path(), entry_ec);
             !entry_ec && session != end; session.increment(entry_ec)) {
            std::error_code stat_ec;
            if (!session->is_directory(stat_ec) || stat_ec) continue;
            const fs::path file = session->path() / "trajectory.jsonl";
            const auto size = fs::file_size(file, stat_ec);
            if (stat_ec || size < kTrajectoryCompactionMinBytes) continue;
            Candidate candidate;
            candidate.project_dir = path_to_utf8(project->path());
            candidate.session_id = path_to_utf8(session->path().filename());
            candidate.key = path_to_utf8(project->path().filename()) + "/" +
                            candidate.session_id;
            candidate.size = static_cast<std::uint64_t>(size);
            candidate.modified = modified_ms(file);
            found.push_back(std::move(candidate));
        }
    }
    std::sort(found.begin(), found.end(),
              [](const Candidate& a, const Candidate& b) {
                  return a.size > b.size;
              });
    return found;
}

struct Stamp {
    std::uint64_t size = 0;
    std::int64_t modified = 0;
};

std::map<std::string, Stamp> load_index(const fs::path& path) {
    std::map<std::string, Stamp> index;
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) return index;
    const auto parsed = nlohmann::json::parse(input, nullptr, false);
    if (!parsed.is_object()) return index;
    const auto files = parsed.find("files");
    if (files == parsed.end() || !files->is_object()) return index;
    for (auto it = files->begin(); it != files->end(); ++it) {
        if (!it->is_object()) continue;
        Stamp stamp;
        stamp.size = it->value("size", std::uint64_t{0});
        stamp.modified = it->value("modified", std::int64_t{0});
        index[it.key()] = stamp;
    }
    return index;
}

void save_index(const fs::path& path, const std::map<std::string, Stamp>& index) {
    nlohmann::json files = nlohmann::json::object();
    for (const auto& [key, stamp] : index) {
        files[key] = {{"size", stamp.size}, {"modified", stamp.modified}};
    }
    atomic_write_file(path_to_utf8(path),
                      nlohmann::json{{"version", 1}, {"files", files}}.dump());
}

} // namespace

TrajectoryCompactionResult compact_trajectory_file(
    const std::string& project_dir,
    const std::string& session_id,
    const TrajectoryStopCheck& should_stop,
    const TrajectoryCommitGuard& guard) {
    TrajectoryCompactionResult result;
    const std::string path =
        SessionTrajectoryStorage::file_path(project_dir, session_id);
    if (path.empty()) return result;

    switch (probe(path, should_stop)) {
    case Probe::Legacy: break;
    case Probe::Compact: result.status = Status::AlreadyCompact; return result;
    case Probe::Stopped: result.status = Status::Stopped; return result;
    case Probe::Unreadable: return result;
    }

    const fs::path target = path_from_utf8(path);
    fs::path temp = target;
    temp += ".compact.tmp";
    remove_quietly(temp);

    // 读取和写入的句柄都在替换之前关掉:Windows 上目标文件开着就换不了。
    std::string identity;
    Rewrite outcome = Rewrite::Failed;
    {
        TrajectoryLineReader input(path);
        if (!input.valid()) return result;
        identity = input.identity();
        result.bytes_before = input.size();
        result.bytes_after = input.size();
        AppendFile output;
        if (output.open(temp)) outcome = rewrite(input, output, should_stop);
    }
    if (outcome != Rewrite::Done) {
        remove_quietly(temp);
        result.status = outcome == Rewrite::Stopped ? Status::Stopped
            : outcome == Rewrite::Unsupported ? Status::AlreadyCompact
            : Status::Failed;
        return result;
    }

    std::error_code ec;
    const auto compacted = fs::file_size(temp, ec);
    // 省不下一成就不换:换文件本身有风险,不值得。
    if (ec || compacted > result.bytes_before - result.bytes_before / 10) {
        remove_quietly(temp);
        result.status = ec ? Status::Failed : Status::AlreadyCompact;
        return result;
    }

    Status status = Status::Busy;
    const std::uint64_t expected_size = result.bytes_before;
    guarded(guard, [&status, &project_dir, &session_id, &path, &identity,
                    &temp, &target, expected_size] {
        // 替换的一瞬间独占会话:任何进程正开着这个会话都会失败,留到下次。
        WriterLease lease(project_dir, session_id);
        if (!lease.acquire_for_cleanup()) return false;
        // 拿到独占之后再确认一遍:读取期间有人追加过,临时文件就少了那几条。
        bool unchanged = false;
        {
            const SessionFileReader current(path);
            unchanged = current.valid() && current.identity() == identity &&
                        current.size() == expected_size;
        }
        if (!unchanged) {
            status = Status::Changed;
            return false;
        }
        std::error_code rename_error;
        fs::rename(temp, target, rename_error);
        status = rename_error ? Status::Failed : Status::Compacted;
        return !rename_error;
    });
    result.status = status;
    if (status != Status::Compacted) {
        remove_quietly(temp);
        return result;
    }
    result.bytes_after = static_cast<std::uint64_t>(compacted);
    return result;
}

TrajectorySweepSummary sweep_trajectory_files(
    const std::string& data_dir,
    const TrajectoryStopCheck& should_stop,
    const TrajectoryCommitGuard& guard) {
    TrajectorySweepSummary summary;
    if (data_dir.empty()) return summary;
    const fs::path root = path_from_utf8(data_dir);

    SweepLock lock;
    if (!lock.try_acquire(root / ".session-writer-locks" /
                          "trajectory-compaction.lock")) {
        summary.another_process_running = true;
        return summary;
    }

    const fs::path index_path = root / "cache" / "trajectory-compaction.json";
    const auto previous = load_index(index_path);
    const auto candidates = find_candidates(root / "projects", should_stop);
    summary.candidates = candidates.size();

    std::map<std::string, Stamp> index = previous;
    bool index_changed = false;
    if (!stop_requested(should_stop)) {
        // 只保留仍然存在的文件的记录,索引不会无限长大。
        std::set<std::string> alive;
        for (const auto& candidate : candidates) alive.insert(candidate.key);
        for (auto it = index.begin(); it != index.end();) {
            if (alive.count(it->first)) {
                ++it;
            } else {
                it = index.erase(it);
                index_changed = true;
            }
        }
    }
    for (const auto& candidate : candidates) {
        if (stop_requested(should_stop)) break;
        const auto known = index.find(candidate.key);
        if (known != index.end() && known->second.size == candidate.size &&
            known->second.modified == candidate.modified) {
            continue;
        }

        const auto result = compact_trajectory_file(
            candidate.project_dir, candidate.session_id, should_stop, guard);
        if (result.status == Status::Stopped) break;
        if (result.status != Status::Compacted &&
            result.status != Status::AlreadyCompact) {
            continue;
        }
        const fs::path file = path_from_utf8(SessionTrajectoryStorage::file_path(
            candidate.project_dir, candidate.session_id));
        std::error_code ec;
        const auto size = fs::file_size(file, ec);
        if (ec) continue;
        index[candidate.key] = {static_cast<std::uint64_t>(size),
                                modified_ms(file)};
        index_changed = true;
        if (result.status == Status::Compacted) {
            ++summary.compacted;
            summary.bytes_reclaimed += result.bytes_before - result.bytes_after;
            LOG_INFO("[trajectory] compacted " + candidate.key + " " +
                     std::to_string(result.bytes_before) + " -> " +
                     std::to_string(result.bytes_after) + " bytes");
            // 大文件一个就要几分钟,每压完一个就落一次索引,中途退出不白干。
            guarded(guard, [&index_path, &index] {
                save_index(index_path, index);
                return true;
            });
        }
    }
    if (index_changed) {
        guarded(guard, [&index_path, &index] {
            save_index(index_path, index);
            return true;
        });
    }
    return summary;
}

} // namespace acecode

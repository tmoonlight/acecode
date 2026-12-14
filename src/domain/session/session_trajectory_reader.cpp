#include "session_trajectory_reader.hpp"

#include "session_trajectory_lines.hpp"
#include "session_trajectory_requests.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <deque>
#include <filesystem>
#include <string_view>
#include <utility>

namespace acecode {
namespace {

// 留在窗口里、还没还原的一条记录。model_request 只带着共享指针,等确定它
// 落在返回范围内再还原,被挤出窗口的记录不花这份力气。
struct PendingRecord {
    SessionTrajectoryRecord record;
    TrajectoryRequestHydrator::Snapshot request;
    bool is_request = false;
};

SessionTrajectoryRecord finish(PendingRecord&& pending) {
    if (pending.is_request) {
        pending.record.payload = TrajectoryRequestHydrator::hydrate(
            std::move(pending.record.payload), pending.request);
    }
    return std::move(pending.record);
}

std::uint64_t file_bytes(const std::string& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path_from_utf8(path), ec);
    return ec ? 0 : static_cast<std::uint64_t>(size);
}

// 反馈包窗口的条数上限,只为限制快照指针占的内存;真正决定留多少的是字节数。
constexpr std::size_t kTailRecordWindow = 4096;

} // namespace

SessionTrajectoryWindow load_trajectory_window(
    const std::string& path,
    const SessionTrajectoryWindowQuery& query,
    const SessionTrajectoryObserver& observer) {
    SessionTrajectoryWindow window;
    const std::size_t limit = std::clamp<std::size_t>(
        query.limit == 0 ? kSessionTrajectoryDefaultPageSize : query.limit,
        1,
        kSessionTrajectoryMaxPageSize);

    if (file_bytes(path) > kSessionTrajectoryMaxScanBytes) {
        window.skipped_oversize = true;
        window.latest_sequence = SessionTrajectoryStorage::last_sequence(path);
        return window;
    }

    TrajectoryRequestHydrator hydrator(/*prompt_only=*/true);
    std::deque<PendingRecord> pending;
    std::size_t accepted = 0;
    window.diagnostics = SessionTrajectoryStorage::scan(
        path,
        [&window, &hydrator, &pending, &accepted, &query, &observer, limit](
            SessionTrajectoryRecord& record) {
            window.any_record = true;
            window.latest_sequence = record.sequence;
            if (observer) observer(record);

            const bool is_request = TrajectoryRequestHydrator::is_request(record);
            // 后面的记录可能引用这条请求的内容,不在页内也要过一遍还原器。
            if (is_request) hydrator.consume(record);

            const bool in_range = query.tail
                ? (!query.has_before || record.sequence < query.before)
                : record.sequence > query.after;
            if (!in_range) return true;
            ++accepted;
            if (!query.tail && pending.size() >= limit) {
                window.has_more = true;
                return true;
            }

            PendingRecord entry;
            entry.is_request = is_request;
            if (is_request) {
                entry.request =
                    TrajectoryRequestHydrator::prompt_only(hydrator.current());
            }
            entry.record = std::move(record);
            pending.push_back(std::move(entry));
            if (query.tail && pending.size() > limit) pending.pop_front();
            return true;
        });

    window.has_older = query.tail && accepted > pending.size();
    window.records.reserve(pending.size());
    for (auto& entry : pending) {
        window.records.push_back(finish(std::move(entry)));
    }
    return window;
}

HydratedTrajectoryTail load_hydrated_trajectory_tail(const std::string& path,
                                                     std::size_t max_bytes) {
    HydratedTrajectoryTail tail;
    TrajectoryLineReader input(path);
    if (!input.valid()) return tail;
    tail.available = true;
    tail.file_bytes = input.size();

    // 只有 model_request 要解析并还原;其余各行(包括解析不了的坏行)原样带上,
    // 排查文件损坏时坏行本身就是线索。
    struct TailLine {
        std::string raw;
        PendingRecord request;
        std::size_t bytes = 0;
        bool terminated = true;
    };
    TrajectoryRequestHydrator hydrator;
    std::deque<TailLine> pending;
    std::size_t pending_bytes = 0;
    bool dropped = false;
    std::string buffer;
    bool terminated = true;
    while (input.next(buffer, &terminated)) {
        TailLine entry;
        entry.terminated = terminated;
        entry.bytes = buffer.size() + (entry.terminated ? 1 : 0);
        std::string_view view(buffer);
        if (!view.empty() && view.back() == '\r') view.remove_suffix(1);
        if (view.find("\"model_request\"") != std::string_view::npos) {
            const auto parsed =
                nlohmann::json::parse(view.begin(), view.end(), nullptr, false);
            SessionTrajectoryRecord record;
            if (!parsed.is_discarded() &&
                session_trajectory_record_from_json(parsed, &record) &&
                TrajectoryRequestHydrator::is_request(record)) {
                hydrator.consume(record);
                entry.request.is_request = true;
                entry.request.request = hydrator.current();
                entry.request.record = std::move(record);
            }
        }
        if (!entry.request.is_request) {
            entry.raw = std::move(buffer);
            if (entry.terminated) entry.raw.push_back('\n');
        }
        pending_bytes += entry.bytes;
        pending.push_back(std::move(entry));
        // 还原后的记录不会比文件里的更短。去掉最老的一行之后剩下的已经够装满
        // 上限,它就不可能进结果,提前丢掉(旧格式每条请求 1 MB 以上,攒着会
        // 吃掉几个 GB 内存)。
        while (pending.size() > 1 &&
               (pending.size() > kTailRecordWindow ||
                pending_bytes - pending.front().bytes >= max_bytes)) {
            pending_bytes -= pending.front().bytes;
            pending.pop_front();
            dropped = true;
        }
    }

    // 从最新的一行往回装,装到超出上限为止。
    std::vector<std::string> lines;
    std::size_t total = 0;
    while (!pending.empty()) {
        TailLine entry = std::move(pending.back());
        pending.pop_back();
        std::string line = std::move(entry.raw);
        if (entry.request.is_request) {
            line = session_trajectory_record_to_json(
                finish(std::move(entry.request))).dump(
                    -1, ' ', false, nlohmann::json::error_handler_t::replace);
            if (entry.terminated) line.push_back('\n');
        }
        if (total + line.size() > max_bytes) {
            dropped = true;
            if (lines.empty() && max_bytes > 0) {
                lines.push_back(line.substr(line.size() - max_bytes));
            }
            break;
        }
        total += line.size();
        lines.push_back(std::move(line));
    }
    tail.truncated = dropped;
    for (auto line = lines.rbegin(); line != lines.rend(); ++line) {
        tail.text += *line;
    }
    return tail;
}

} // namespace acecode

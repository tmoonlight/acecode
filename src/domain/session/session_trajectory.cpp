#include "session_trajectory.hpp"

#include "session_trajectory_lines.hpp"
#include "session_trajectory_requests.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <mutex>
#include <string_view>

namespace fs = std::filesystem;

namespace acecode {

TrajectoryLineReader::TrajectoryLineReader(const std::string& path)
    : file_(path) {}

bool TrajectoryLineReader::next(std::string& line, bool* terminated) {
    constexpr std::uint64_t kBlock = 1024 * 1024;
    line.clear();
    for (;;) {
        if (cursor_ >= block_.size()) {
            if (failed_ || offset_ >= file_.size()) {
                if (terminated) *terminated = false;
                return !failed_ && !line.empty();
            }
            try {
                block_ = file_.read(offset_, kBlock);
            } catch (...) {
                block_.clear();
            }
            cursor_ = 0;
            if (block_.empty()) {
                // 文件在读的过程中被截短或换掉了。
                failed_ = true;
                continue;
            }
            offset_ += block_.size();
        }
        const auto newline = block_.find('\n', cursor_);
        if (newline == std::string::npos) {
            line.append(block_, cursor_, std::string::npos);
            cursor_ = block_.size();
            continue;
        }
        line.append(block_, cursor_, newline - cursor_);
        cursor_ = newline + 1;
        if (terminated) *terminated = true;
        return true;
    }
}

namespace {

std::mutex& trajectory_append_mutex() {
    static std::mutex mu;
    return mu;
}

bool parse_record_line(std::string_view line,
                       SessionTrajectoryRecord* record) {
    if (!record || line.empty()) return false;
    try {
        return session_trajectory_record_from_json(
            nlohmann::json::parse(line.begin(), line.end()), record);
    } catch (...) {
        return false;
    }
}

template <typename Visitor>
SessionTrajectoryLoadDiagnostics visit_records(const std::string& path,
                                                Visitor&& visitor) {
    SessionTrajectoryLoadDiagnostics diagnostics;
    TrajectoryLineReader input(path);
    if (!input.valid()) return diagnostics;

    std::string buffer;
    bool terminated = true;
    while (input.next(buffer, &terminated)) {
        const bool is_tail = !terminated;
        std::string_view line(buffer);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);

        if (!line.empty()) {
            SessionTrajectoryRecord record;
            if (parse_record_line(line, &record)) {
                record.encoded_bytes = buffer.size() + 1;
                if (is_tail) diagnostics.recovered_unterminated_record = true;
                if (!visitor(record)) return diagnostics;
            } else if (is_tail) {
                diagnostics.ignored_partial_tail = true;
            } else {
                ++diagnostics.malformed_complete_records;
            }
        }
    }
    return diagnostics;
}

// 把 model_request 从文件里的增量形式换回全量。
void restore_request(TrajectoryRequestHydrator& hydrator,
                     SessionTrajectoryRecord& record) {
    if (!TrajectoryRequestHydrator::is_request(record)) return;
    hydrator.consume(record);
    record.payload = TrajectoryRequestHydrator::hydrate(
        std::move(record.payload), hydrator.current());
}

bool read_range(const SessionFileReader& input, std::uint64_t start,
                std::string& out, std::uint64_t size) {
    try {
        out = input.read(start, size);
    } catch (...) {
        return false;
    }
    return out.size() == size;
}

// 从 end 往前找上一行的起点(end 指向这一行末尾的换行符或文件结尾)。
// 读失败返回 false。
bool line_start_before(const SessionFileReader& input, std::uint64_t end,
                       std::uint64_t* start) {
    constexpr std::uint64_t kBlock = 64 * 1024;
    std::string block;
    std::uint64_t cursor = end;
    while (cursor > 0) {
        const std::uint64_t size = std::min(kBlock, cursor);
        cursor -= size;
        if (!read_range(input, cursor, block, size)) return false;
        const auto newline = block.rfind('\n');
        if (newline != std::string::npos) {
            *start = cursor + newline + 1;
            return true;
        }
    }
    *start = 0;
    return true;
}

} // namespace

nlohmann::json session_trajectory_record_to_json(
    const SessionTrajectoryRecord& record) {
    return nlohmann::json{
        {"schema_version", record.schema_version},
        {"sequence", record.sequence},
        {"timestamp_ms", record.timestamp_ms},
        {"type", record.type},
        {"payload", record.payload.is_null()
            ? nlohmann::json::object()
            : record.payload},
    };
}

bool session_trajectory_record_from_json(
    const nlohmann::json& value,
    SessionTrajectoryRecord* record) {
    if (!record || !value.is_object()) return false;
    if (!value.contains("schema_version") ||
        !value["schema_version"].is_number_integer() ||
        !value.contains("sequence") ||
        (!value["sequence"].is_number_unsigned() &&
         !value["sequence"].is_number_integer()) ||
        !value.contains("timestamp_ms") ||
        (!value["timestamp_ms"].is_number_integer() &&
         !value["timestamp_ms"].is_number_unsigned()) ||
        !value.contains("type") || !value["type"].is_string() ||
        value["type"].get_ref<const std::string&>().empty()) {
        return false;
    }

    const auto schema_version = value["schema_version"].get<int>();
    if (schema_version <= 0) return false;

    std::uint64_t sequence = 0;
    if (value["sequence"].is_number_unsigned()) {
        sequence = value["sequence"].get<std::uint64_t>();
    } else {
        const auto signed_sequence = value["sequence"].get<std::int64_t>();
        if (signed_sequence <= 0) return false;
        sequence = static_cast<std::uint64_t>(signed_sequence);
    }
    if (sequence == 0) return false;

    std::int64_t timestamp_ms = 0;
    if (value["timestamp_ms"].is_number_unsigned()) {
        const auto raw = value["timestamp_ms"].get<std::uint64_t>();
        if (raw > static_cast<std::uint64_t>(
                      std::numeric_limits<std::int64_t>::max())) {
            return false;
        }
        timestamp_ms = static_cast<std::int64_t>(raw);
    } else {
        timestamp_ms = value["timestamp_ms"].get<std::int64_t>();
    }
    if (timestamp_ms < 0) return false;

    record->schema_version = schema_version;
    record->sequence = sequence;
    record->timestamp_ms = timestamp_ms;
    record->type = value["type"].get<std::string>();
    record->payload = value.value("payload", nlohmann::json::object());
    return true;
}

std::string SessionTrajectoryStorage::file_path(
    const std::string& project_dir,
    const std::string& session_id) {
    if (project_dir.empty() || session_id.empty()) return {};
    return path_to_utf8(path_from_utf8(project_dir) /
                        path_from_utf8(session_id) /
                        "trajectory.jsonl");
}

bool SessionTrajectoryStorage::append(
    const std::string& path,
    const SessionTrajectoryRecord& record,
    std::size_t* bytes_written) {
    if (bytes_written) *bytes_written = 0;
    if (path.empty() || record.sequence == 0 || record.type.empty() ||
        record.schema_version <= 0 || record.timestamp_ms < 0) {
        return false;
    }

    std::string encoded;
    try {
        encoded = session_trajectory_record_to_json(record).dump(-1);
    } catch (...) {
        return false;
    }

    std::lock_guard<std::mutex> lock(trajectory_append_mutex());
    const fs::path native_path = path_from_utf8(path);
    std::error_code ec;
    const fs::path parent = native_path.parent_path();
    if (!parent.empty()) {
        fs::create_directories(parent, ec);
        if (ec) return false;
    }

    bool isolate_existing_tail = false;
    if (fs::exists(native_path, ec)) {
        if (ec || !fs::is_regular_file(native_path, ec) || ec) return false;
        const auto size = fs::file_size(native_path, ec);
        if (ec) return false;
        if (size > 0) {
            std::ifstream tail(native_path, std::ios::binary);
            if (!tail.is_open()) return false;
            tail.seekg(-1, std::ios::end);
            char last = '\0';
            tail.read(&last, 1);
            if (!tail.good()) return false;
            isolate_existing_tail = last != '\n';
        }
    } else if (ec) {
        return false;
    }

    std::ofstream output(native_path, std::ios::binary | std::ios::app);
    if (!output.is_open()) return false;
    if (isolate_existing_tail) output.put('\n');
    output.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
    output.put('\n');
    output.flush();
    if (!output.good()) return false;
    if (bytes_written) {
        *bytes_written = encoded.size() + 1 + (isolate_existing_tail ? 1 : 0);
    }
    return true;
}

SessionTrajectoryLoadDiagnostics SessionTrajectoryStorage::scan(
    const std::string& path,
    const RecordVisitor& visitor) {
    if (!visitor) return {};
    return visit_records(path, visitor);
}

SessionTrajectoryPage SessionTrajectoryStorage::load_page(
    const std::string& path,
    std::uint64_t after,
    std::size_t limit) {
    SessionTrajectoryPage page;
    limit = std::clamp<std::size_t>(
        limit == 0 ? kSessionTrajectoryDefaultPageSize : limit,
        1,
        kSessionTrajectoryMaxPageSize);

    bool saw_extra = false;
    TrajectoryRequestHydrator hydrator;
    page.diagnostics = visit_records(
        path, [&page, &saw_extra, &hydrator, after, limit](
                  SessionTrajectoryRecord& record) {
            // 页外的请求也要过还原器:后面的记录可能引用它的内容。
            restore_request(hydrator, record);
            if (record.sequence <= after) return true;
            if (page.records.size() >= limit) {
                saw_extra = true;
                return false;
            }
            page.records.push_back(std::move(record));
            return true;
        });
    page.has_more = saw_extra;
    page.next_after = page.records.empty()
        ? after
        : page.records.back().sequence;
    return page;
}

std::vector<SessionTrajectoryRecord> SessionTrajectoryStorage::load_all(
    const std::string& path,
    SessionTrajectoryLoadDiagnostics* diagnostics) {
    std::vector<SessionTrajectoryRecord> records;
    TrajectoryRequestHydrator hydrator;
    auto loaded_diagnostics = visit_records(
        path, [&records, &hydrator](SessionTrajectoryRecord& record) {
            restore_request(hydrator, record);
            records.push_back(std::move(record));
            return true;
        });
    if (diagnostics) *diagnostics = loaded_diagnostics;
    return records;
}

std::uint64_t SessionTrajectoryStorage::last_sequence(
    const std::string& path) {
    const SessionFileReader input(path);
    if (!input.valid() || input.size() == 0) return 0;

    // 从最后一行往前找第一条能解析的记录:最后一行可能是崩溃留下的半行。
    std::uint64_t end = input.size();
    std::string line;
    while (end > 0) {
        std::uint64_t start = 0;
        if (!line_start_before(input, end, &start) ||
            !read_range(input, start, line, end - start)) {
            return 0;
        }
        std::string_view view(line);
        while (!view.empty() && (view.back() == '\n' || view.back() == '\r')) {
            view.remove_suffix(1);
        }
        SessionTrajectoryRecord record;
        if (parse_record_line(view, &record)) return record.sequence;
        if (start == 0) break;
        end = start - 1;
    }
    return 0;
}

} // namespace acecode

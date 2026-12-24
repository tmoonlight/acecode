#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <filesystem>
#include <optional>
#include <tuple>
#include <vector>

namespace acecode {

struct FileReadEditMetadata {
    std::string encoding;
    std::string line_ending;
    int start_line = 0;
    int end_line = 0;
    bool lossy = false;
    size_t lossy_replacement_count = 0;
};

// Tracks file modification times to detect concurrent external edits.
// Thread-safe: guarded by internal mutex.
class MtimeTracker {
public:
    using clock = std::filesystem::file_time_type;

    class FileWriteGuard {
    public:
        explicit FileWriteGuard(std::shared_ptr<std::mutex> mutex);
        FileWriteGuard(FileWriteGuard&&) noexcept = default;
        FileWriteGuard& operator=(FileWriteGuard&&) noexcept = delete;
        FileWriteGuard(const FileWriteGuard&) = delete;
        FileWriteGuard& operator=(const FileWriteGuard&) = delete;

    private:
        std::shared_ptr<std::mutex> mutex_;
        std::unique_lock<std::mutex> lock_;
    };

    enum class ReadBaselineStatus {
        Ok,
        NotRead,
        UnsafeRead,
        ExternallyModified
    };

    struct ReadBaselineCheck {
        ReadBaselineStatus status = ReadBaselineStatus::Ok;
        bool content_unchanged_after_mtime_change = false;
    };

    // scope = 会话 id。daemon 一个进程服务多个会话(含子代理),「上次读过、
    // 没变」只对同一会话成立:别的会话从没见过那份内容,给它 unchanged 占位
    // 等于让它什么都读不到。空 scope 是不区分会话的旧行为(单测与无会话调用)。
    struct ReadObservationKey {
        std::string scope;
        std::string path;
        int start_line = 0;
        int end_line = 0;
        bool byte_mode = false;
        uint64_t byte_offset = 0;
        size_t max_bytes = 0;

        bool operator<(const ReadObservationKey& other) const {
            return std::tie(scope, path, start_line, end_line, byte_mode,
                            byte_offset, max_bytes) <
                   std::tie(other.scope, other.path, other.start_line,
                            other.end_line, other.byte_mode, other.byte_offset,
                            other.max_bytes);
        }
        bool operator==(const ReadObservationKey& other) const {
            return scope == other.scope && path == other.path &&
                   start_line == other.start_line &&
                   end_line == other.end_line &&
                   byte_mode == other.byte_mode &&
                   byte_offset == other.byte_offset &&
                   max_bytes == other.max_bytes;
        }
    };

    struct ReadObservation {
        clock mtime;
        std::string tool_call_id;
        std::string persisted_output_path;
    };

    // 旁路读取作用域(侧边对话的只读工具):存活期间,**本线程**上的读取既不登记
    // 编辑基线 / 重复读取观察,也不命中「未变化」短桩。旁路读到的内容只进侧边
    // 对话,主代理没看过;照常登记的话,主代理随后读同一文件会拿到一个它从没见过
    // 内容的短桩,或凭这次读取的基线直接编辑。可嵌套。
    class DetachedReadScope {
    public:
        DetachedReadScope();
        ~DetachedReadScope();
        DetachedReadScope(const DetachedReadScope&) = delete;
        DetachedReadScope& operator=(const DetachedReadScope&) = delete;
        static bool active();

    private:
        bool previous_;
    };

    // Record the mtime of a file at the time it was read or observed by the agent.
    void record_read(const std::string& path);

    // Record a full or partial read. Full reads keep content so later edit checks can
    // distinguish real external changes from timestamp-only churn.
    void record_read(const std::string& path, const std::string& content, bool partial);
    void record_read(const std::string& path,
                     const std::string& normalized_content,
                     bool partial,
                     const FileReadEditMetadata& metadata);

    // Seed a full-file baseline from resumed transcript history. The stored
    // mtime is intentionally stale so validation re-checks current content
    // before allowing a write.
    void seed_transcript_read_baseline(const std::string& path,
                                       const std::string& normalized_content,
                                       const FileReadEditMetadata& metadata);

    // Claude Code style read-observation cache: repeated file_read calls for
    // the same requested range can return a compact unchanged stub when the
    // file mtime has not changed since the previous actual read.
    bool has_unchanged_read_observation(
        const std::string& path,
        int start_line,
        int end_line,
        bool byte_mode = false,
        uint64_t byte_offset = 0,
        size_t max_bytes = 0,
        const std::string& scope = {}
    ) const;
    std::optional<ReadObservation> unchanged_read_observation(
        const std::string& path,
        int start_line,
        int end_line,
        bool byte_mode = false,
        uint64_t byte_offset = 0,
        size_t max_bytes = 0,
        const std::string& scope = {}
    ) const;
    void record_read_observation(const std::string& path,
                                 int start_line,
                                 int end_line,
                                 bool byte_mode = false,
                                 uint64_t byte_offset = 0,
                                 size_t max_bytes = 0,
                                 const std::string& scope = {});
    void record_read_observation_result(const std::string& path,
                                        int start_line,
                                        int end_line,
                                        const std::string& tool_call_id,
                                        const std::string& persisted_output_path,
                                        bool byte_mode = false,
                                        uint64_t byte_offset = 0,
                                        size_t max_bytes = 0,
                                        const std::string& scope = {});
    void invalidate_read_observations(const std::string& path);
    void clear_read_observations();

    // A human or another trusted UI wrote the file outside the agent tool
    // protocol. Drop both the edit baseline and repeated-read observations so
    // the agent must read the new bytes before a later file_edit/file_write.
    void invalidate_agent_read_state(const std::string& path);

    // 二进制文稿只记录本会话实际见过的完整内容摘要。写入方仍须在文件锁内校验磁盘内容。
    void record_document_revision(const std::string& path, const std::string& scope,
                                  const std::string& revision);
    std::optional<std::string> document_revision(const std::string& path,
                                                 const std::string& scope) const;

    // Check if a file has been externally modified since the last recorded read.
    // Returns true if the file was modified externally (mtime changed).
    // Returns false if no record exists or mtime is unchanged.
    bool was_externally_modified(const std::string& path) const;

    // Require a prior non-lossy read baseline before editing. Full reads keep content
    // so timestamp-only churn can still be accepted; ranged reads are accepted only
    // while the recorded mtime is unchanged.
    ReadBaselineCheck validate_read_baseline_for_edit(
        const std::string& path,
        const std::string& current_content
    ) const;

    // Update the record after a successful write (so subsequent edits don't false-alarm).
    void record_write(const std::string& path);
    void record_write(const std::string& path, const std::string& content);

    std::optional<FileReadEditMetadata> read_metadata(const std::string& path) const;

    // Serialize validate-and-write sections per file so concurrent tool calls cannot
    // interleave after the stale-file check.
    FileWriteGuard acquire_write_guard(const std::string& path);

    static MtimeTracker& instance();

private:
    struct Record {
        clock mtime;
        bool partial = false;
        std::optional<std::string> content;
        std::optional<FileReadEditMetadata> metadata;
    };

    struct DocumentRevision {
        std::string path;
        std::string scope;
        std::string revision;
    };

    mutable std::mutex mu_;
    std::map<std::string, Record> records_;
    std::vector<DocumentRevision> document_revisions_;
    std::map<ReadObservationKey, ReadObservation> read_observations_;
    std::vector<ReadObservationKey> read_observation_lru_;
    std::map<std::string, std::weak_ptr<std::mutex>> file_locks_;
};

} // namespace acecode

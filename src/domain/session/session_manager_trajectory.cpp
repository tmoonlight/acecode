// SessionManager 的轨迹记录(<session_id>/trajectory.jsonl):给轨迹页面和反馈包
// 用的诊断数据,模型看不到,写失败不影响会话记录本身。单独成文件让
// session_manager.cpp 保持在行数基线内。
#include "session_manager.hpp"

#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <chrono>
#include <filesystem>
#include <utility>

namespace acecode {

bool SessionManager::record_trajectory_event(
    std::string type,
    nlohmann::json payload,
    std::int64_t timestamp_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    return record_trajectory_event_locked(
        std::move(type), std::move(payload), timestamp_ms);
}

bool SessionManager::record_model_request(
    nlohmann::json head,
    const std::vector<std::string>& messages,
    const std::string& tools) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string path;
    if (!prepare_trajectory_locked(&path)) return false;

    if (trajectory_bytes_ >= kTrajectoryRequestBodyLimitBytes) {
        trajectory_requests_.reset();
        return record_trajectory_event_locked(
            kTrajectoryRequestType,
            TrajectoryRequestEncoder::omitted(std::move(head), messages.size()),
            0);
    }

    auto prepared = trajectory_requests_.prepare(std::move(head), messages, tools);
    nlohmann::json payload = std::move(prepared.payload);
    if (!record_trajectory_event_locked(
            kTrajectoryRequestType, std::move(payload), 0)) {
        // 这条没落盘,下一条不能再引用它之前的内容:清空后自然写成全量。
        trajectory_requests_.reset();
        return false;
    }
    trajectory_requests_.commit(std::move(prepared), trajectory_sequence_);
    return true;
}

std::string SessionManager::current_trajectory_path() const {
    std::lock_guard<std::mutex> lk(mu_);
    return SessionTrajectoryStorage::file_path(project_dir_, session_id_);
}

bool SessionManager::prepare_trajectory_locked(std::string* path) {
    if (!started_) return false;
    if (!ensure_created()) return false;

    *path = SessionTrajectoryStorage::file_path(project_dir_, session_id_);
    if (path->empty()) return false;
    if (!trajectory_sequence_initialized_) {
        trajectory_sequence_ = SessionTrajectoryStorage::last_sequence(*path);
        std::error_code ec;
        const auto size = std::filesystem::file_size(path_from_utf8(*path), ec);
        trajectory_bytes_ = ec ? 0 : static_cast<std::uint64_t>(size);
        trajectory_requests_.reset();
        trajectory_sequence_initialized_ = true;
    }
    return true;
}

bool SessionManager::record_trajectory_event_locked(
    std::string type,
    nlohmann::json payload,
    std::int64_t timestamp_ms) {
    if (type.empty()) return false;
    std::string path;
    if (!prepare_trajectory_locked(&path)) return false;
    if (timestamp_ms <= 0) {
        timestamp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }

    SessionTrajectoryRecord record;
    record.sequence = trajectory_sequence_ + 1;
    record.timestamp_ms = timestamp_ms;
    record.type = std::move(type);
    record.payload = payload.is_null()
        ? nlohmann::json::object()
        : std::move(payload);
    std::size_t written = 0;
    if (!SessionTrajectoryStorage::append(path, record, &written)) {
        trajectory_sequence_initialized_ = false;
        LOG_WARN("[trajectory] failed to append session=" + session_id_ +
                 " type=" + record.type);
        return false;
    }
    trajectory_sequence_ = record.sequence;
    trajectory_bytes_ += written;
    return true;
}

} // namespace acecode

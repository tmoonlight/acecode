#include "trajectory_maintenance.hpp"

#include "environment/data_dir_migration.hpp"
#include "session/session_trajectory_compaction.hpp"
#include "utils/logger.hpp"

#include <chrono>
#include <exception>
#include <functional>
#include <shared_mutex>
#include <utility>

namespace acecode {
namespace {

constexpr std::chrono::seconds kStartDelay{90};
constexpr std::chrono::hours kInterval{6};
// 别的进程正在扫时隔一会儿再看:它中途退出的话,由这个进程接着做。
constexpr std::chrono::minutes kBusyRetry{15};

// 数据目录迁移进行中(闸门被独占)或刚完成(闸门关到重启)时都不能再写。
bool migration_in_the_way() {
    if (environment::data_dir_writes_blocked()) return true;
    std::shared_lock<std::shared_mutex> gate(
        environment::data_dir_write_mutex(), std::try_to_lock);
    return !gate.owns_lock();
}

bool commit_outside_migration(const std::function<bool()>& commit) {
    std::shared_lock<std::shared_mutex> gate(
        environment::data_dir_write_mutex(), std::try_to_lock);
    if (!gate.owns_lock() || environment::data_dir_writes_blocked()) return false;
    return commit();
}

void run(const std::string& data_dir, const StopToken& stop) {
    if (stop.wait_for(kStartDelay)) return;
    while (!stop.stop_requested()) {
        bool another_process_running = false;
        try {
            const auto summary = sweep_trajectory_files(
                data_dir,
                [stop] { return stop.stop_requested() || migration_in_the_way(); },
                commit_outside_migration);
            another_process_running = summary.another_process_running;
            if (summary.compacted > 0) {
                LOG_INFO("[trajectory] maintenance compacted " +
                         std::to_string(summary.compacted) + " file(s), freed " +
                         std::to_string(summary.bytes_reclaimed) + " bytes");
            }
        } catch (const std::exception& error) {
            LOG_WARN(std::string("[trajectory] maintenance failed: ") +
                     error.what());
        } catch (...) {
            LOG_WARN("[trajectory] maintenance failed");
        }
        if (another_process_running) {
            if (stop.wait_for(kBusyRetry)) return;
        } else if (stop.wait_for(kInterval)) {
            return;
        }
    }
}

} // namespace

TrajectoryMaintenance::TrajectoryMaintenance(std::string data_dir)
    : worker_([data_dir = std::move(data_dir)](StopToken stop) {
          run(data_dir, stop);
      }) {}

} // namespace acecode

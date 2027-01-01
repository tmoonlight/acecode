#pragma once
#include <ace_mobile/protocol.hpp>
#include "utils/joining_thread.hpp"
#include "video_shelf.hpp"
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace acecode::daemon {
// Reading git, searching or creating a worktree may take seconds. The thread
// that carries the phone's traffic starts such work here and collects the
// answer later, so messages and approvals never wait behind it.
struct MobileJob {
    std::atomic<bool> done{false};
    ace::mobile::Json result; // Read only once done.
};

class MobileJobs {
public:
    static constexpr size_t limit = 6;
    // Null when too much is going on already. The work must not throw and must
    // own its inputs or borrow only what outlives these jobs.
    std::shared_ptr<MobileJob> start(std::function<ace::mobile::Json()> work) {
        std::lock_guard<std::mutex> lock(mutex_);
        running_.erase(std::remove_if(running_.begin(),running_.end(),[](const Running& item) {
            return item.job->done.load();
        }),running_.end());
        if (running_.size() >= limit) return nullptr;
        auto job = std::make_shared<MobileJob>(); // Shared by the worker and whoever waits for it.
        running_.push_back({job,JoiningThread([job, work = std::move(work)] {
            job->result = work();
            job->done.store(true);
        })});
        return job;
    }
    VideoShelf videos; // Before the threads below: they may be reading from it.
private:
    struct Running {
        std::shared_ptr<MobileJob> job;
        JoiningThread thread;
    };
    std::mutex mutex_;
    std::vector<Running> running_;
};
} // namespace acecode::daemon

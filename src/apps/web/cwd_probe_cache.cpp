#include "web/cwd_probe_cache.hpp"

#include "utils/abandonable_call.hpp"
#include "utils/cwd_hash.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"

#include <filesystem>
#include <system_error>
#include <utility>

namespace acecode::web {

namespace {

CwdProbe probe_filesystem(const std::string& cwd) {
    CwdProbe result;
    result.hash = compute_cwd_hash(cwd);
    std::error_code ec;
    result.is_directory = std::filesystem::is_directory(path_from_utf8(cwd), ec) && !ec;
    return result;
}

} // namespace

CwdProbeCache::CwdProbeCache(std::chrono::milliseconds first_wait, Prober prober)
    : state_(std::make_shared<State>()), first_wait_(first_wait) {
    state_->prober = prober ? std::move(prober) : Prober(probe_filesystem);
}

void CwdProbeCache::finish(State& state, const std::string& cwd, const CwdProbe& result,
                           Clock::duration cost) {
    const bool slow = cost >= kSlowThreshold;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        auto& entry = state.entries[cwd];
        if (slow && !entry.slow) {
            LOG_WARN("[web] slow working directory probe (" +
                     std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(cost).count()) +
                     " ms), answering from cache meanwhile: " + cwd);
        }
        entry.result = result;
        entry.known = true;
        entry.slow = slow;
        entry.running = false;
        entry.checked = Clock::now();
        ++entry.serial;
    }
    state.cv.notify_all();
}

CwdProbe CwdProbeCache::probe(const std::string& cwd) {
    if (cwd.empty()) return {compute_cwd_hash_unresolved(cwd), false};

    std::unique_lock<std::mutex> lock(state_->mu);
    auto& entry = state_->entries[cwd];
    const auto now = Clock::now();
    if (entry.known && now - entry.checked < (entry.slow ? kSlowFreshFor : kFreshFor)) {
        return entry.result;
    }
    // 已有后台探测在跑、手里又有结果:不排队等,直接用旧的。
    if (entry.running && entry.known) return entry.result;

    if (entry.known && !entry.slow) {
        // 一直很快的路径:在本线程重测。先把时间戳推后,别的线程这段时间用旧结果,
        // 万一这次突然变慢也只卡住这一个调用。
        entry.checked = now;
        lock.unlock();
        const auto started = Clock::now();
        const CwdProbe measured = state_->prober(cwd);
        finish(*state_, cwd, measured, Clock::now() - started);
        return measured;
    }

    if (!entry.running) {
        entry.running = true;
        // 后台线程只持有共享状态和路径的副本,不引用本对象。
        spawn_owned_detached("cwd-probe", [state = state_, cwd] {
            const auto started = Clock::now();
            CwdProbe measured;
            try {
                measured = state->prober(cwd);
            } catch (...) {
                measured = {compute_cwd_hash_unresolved(cwd), false};
            }
            finish(*state, cwd, measured, Clock::now() - started);
        });
    }
    // 上次就很慢的路径:旧结果先用着,不等这一轮。
    if (entry.known) return entry.result;

    const auto serial = entry.serial;
    state_->cv.wait_for(lock, first_wait_, [&entry, serial] { return entry.serial != serial; });
    if (entry.serial != serial) return entry.result;

    // 第一次探测就没等到:先按「目录不在」答复并记下来,后续调用不再各等一遍;
    // 后台探测回来后覆盖。
    LOG_WARN("[web] working directory probe still running after " +
             std::to_string(first_wait_.count()) + " ms, treating as unavailable for now: " + cwd);
    entry.result = {compute_cwd_hash_unresolved(cwd), false};
    entry.known = true;
    entry.slow = true;
    entry.checked = Clock::now();
    return entry.result;
}

} // namespace acecode::web

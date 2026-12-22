#include "document_history.hpp"

#include <algorithm>
#include <set>

namespace acecode::web {

void DocumentHistory::record(const std::string& path, std::string before, std::string after, bool comments_only) {
    std::lock_guard lock(mutex_);
    auto& file = files_[path];
    file.steps.resize(file.done);
    Step step;
    step.id = ++counter_;
    // 接着上一步改的,两步之间那份内容只存一次。
    if (!file.steps.empty() && *file.steps.back().after == before) step.before = file.steps.back().after;
    else step.before = std::make_shared<const std::string>(std::move(before));
    step.after = std::make_shared<const std::string>(std::move(after));
    step.comments_only = comments_only;
    file.steps.push_back(std::move(step));
    file.done = file.steps.size();
    file.used = counter_;
    trim(path);
}

void DocumentHistory::trim(const std::string& path) {
    auto& current = files_[path];
    if (current.steps.size() > kMaxSteps) {
        current.steps.erase(current.steps.begin());
        --current.done;
    }
    const auto size = [this] {
        std::set<const std::string*> seen;
        std::size_t total = 0;
        for (const auto& [name, file] : files_) {
            for (const auto& step : file.steps) for (const auto* bytes : {step.before.get(), step.after.get()}) if (seen.insert(bytes).second) total += bytes->size();
        }
        return total;
    };
    while (size() > kMaxBytes) {
        auto oldest = files_.end(); // 先丢最久没动过的文件,再丢这个文件最早的几步
        for (auto it = files_.begin(); it != files_.end(); ++it) {
            if (it->first != path && (oldest == files_.end() || it->second.used < oldest->second.used)) oldest = it;
        }
        if (oldest != files_.end()) {
            files_.erase(oldest);
        } else if (current.steps.empty()) {
            return;
        } else {
            current.steps.erase(current.steps.begin());
            current.done = std::min(current.done, current.steps.size());
        }
    }
}

std::optional<DocumentHistory::Step> DocumentHistory::next(const std::string& path, bool redo) const {
    std::lock_guard lock(mutex_);
    const auto found = files_.find(path);
    if (found == files_.end()) return std::nullopt;
    const auto& file = found->second;
    if (redo) return file.done < file.steps.size() ? std::optional(file.steps[file.done]) : std::nullopt;
    return file.done ? std::optional(file.steps[file.done - 1]) : std::nullopt;
}

void DocumentHistory::moved(const std::string& path, std::uint64_t id, bool redo) {
    std::lock_guard lock(mutex_);
    const auto found = files_.find(path);
    if (found == files_.end()) return;
    auto& file = found->second;
    const auto at = redo ? file.done : file.done - 1;
    if (at >= file.steps.size() || file.steps[at].id != id) return;
    file.done = redo ? file.done + 1 : file.done - 1;
    file.used = ++counter_;
}

DocumentHistory::Available DocumentHistory::available(const std::string& path) const {
    std::lock_guard lock(mutex_);
    const auto found = files_.find(path);
    if (found == files_.end()) return {};
    return {found->second.done > 0, found->second.done < found->second.steps.size()};
}

} // namespace acecode::web

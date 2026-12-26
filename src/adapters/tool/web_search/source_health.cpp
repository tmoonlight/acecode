#include "backend.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <charconv>
#include <ctime>

namespace acecode::web_search {
namespace {

int seconds_left(SourceHealth::Clock::time_point until, SourceHealth::Clock::time_point now) {
    if (until <= now) return 0;
    return static_cast<int>(std::chrono::ceil<std::chrono::seconds>(until - now).count());
}

} // namespace

int retry_after_seconds(const std::string& header) {
    if (header.empty()) return 0;
    int seconds = 0;
    const auto end = header.data() + header.size();
    const auto result = std::from_chars(header.data(), end, seconds);
    if (result.ec == std::errc{} && result.ptr == end) return std::clamp(seconds, 0, 86400);
    const auto date = curl_getdate(header.c_str(), nullptr);
    if (date < 0) return 0;
    return static_cast<int>(std::clamp(std::difftime(date, std::time(nullptr)), 0.0, 86400.0));
}

std::optional<SearchError> SourceHealth::paused(const std::string& source, Clock::time_point now) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = entries_.find(source);
    if (it == entries_.end()) return {};
    const auto& entry = it->second;
    const int left = seconds_left(entry.until, now);
    if (!left) return {};
    return SearchError{entry.kind, entry.status.status + " (retry in " + std::to_string(left) + "s)",
                       source, left};
}

void SourceHealth::record(const std::string& source, const SearchError* error, int elapsed_ms,
                          Clock::time_point now) {
    using Kind = SearchError::Kind;
    if (error && error->kind == Kind::Disabled) return;
    std::lock_guard<std::mutex> lock(mu_);
    auto& entry = entries_[source];
    // A late sibling request cannot lift a confirmed limit.
    if (entry.until > now && entry.kind == Kind::RateLimited &&
        (!error || error->kind != Kind::RateLimited)) return;
    entry.status = {source, "ok", elapsed_ms};
    if (!error) {
        entry.until = {};
        entry.failures = 0;
        return;
    }
    int pause = 0;
    entry.kind = error->kind;
    switch (error->kind) {
        case Kind::Network:
        case Kind::Parse:
            entry.status.status = error->kind == Kind::Network ? "network" : "parse";
            if (++entry.failures >= 2) pause = 30;
            break;
        case Kind::RateLimited:
            entry.status.status = "rate limited";
            pause = error->retry_after_seconds > 0 ? error->retry_after_seconds : 60;
            break;
        case Kind::Verification:
            entry.status.status = "verification";
            pause = 60;
            break;
        case Kind::ProxyAuth:
            entry.status.status = "proxy sign-in";
            entry.failures = 0;
            break;
        case Kind::Disabled: break;
    }
    entry.until = (std::max)(entry.until, now + std::chrono::seconds(pause));
}

std::vector<SourceStatus> SourceHealth::snapshot(Clock::time_point now) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<SourceStatus> out;
    for (const auto& [name, entry] : entries_) {
        out.push_back(entry.status);
        out.back().cooldown_seconds = seconds_left(entry.until, now);
    }
    return out;
}

} // namespace acecode::web_search

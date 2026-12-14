#pragma once

#include "llm/llm_provider.hpp"
#include "session/session_trajectory.hpp"

#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

namespace acecode::web {

struct LegacyTrajectoryPage {
    std::vector<nlohmann::json> records;
    std::size_t next_after = 0;
    bool has_more = false;
    std::size_t total = 0;
    std::vector<std::string> missing_capabilities;
};

// Stable ids the recorded trajectory already covers. Fed one record at a time
// so the route can collect it while streaming the file instead of holding
// every record in memory.
struct RecordedTrajectoryCoverage {
    // explicit: a braced `{}` argument keeps meaning "no recorded records"
    // (the vector overload) instead of becoming ambiguous.
    explicit RecordedTrajectoryCoverage() = default;

    std::unordered_set<std::string> message_ids;
    std::unordered_set<std::string> tool_call_ids;
    std::unordered_set<std::string> turn_ids;

    void observe(const SessionTrajectoryRecord& record);
};

// Projects only facts present in the canonical transcript. The recorded
// coverage is used for stable-id/tool-call/turn de-duplication when an old
// session has since accumulated a precise trajectory suffix.
LegacyTrajectoryPage project_legacy_trajectory(
    const std::vector<ChatMessage>& messages,
    const RecordedTrajectoryCoverage& coverage,
    std::size_t after = 0,
    std::size_t limit = kSessionTrajectoryDefaultPageSize);
LegacyTrajectoryPage project_legacy_trajectory(
    const std::vector<ChatMessage>& messages,
    const std::vector<SessionTrajectoryRecord>& recorded_records,
    std::size_t after = 0,
    std::size_t limit = kSessionTrajectoryDefaultPageSize);

} // namespace acecode::web

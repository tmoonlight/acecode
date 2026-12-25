#pragma once

#include "llm/llm_provider.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace acecode {

// Model that answered one or more steps of a turn. `name` is the saved-model
// name shown by the model picker; empty when the session had none.
struct TurnUsageModel {
    std::string provider;
    std::string model;
    std::string name;

    bool operator==(const TurnUsageModel& other) const {
        return provider == other.provider && model == other.model && name == other.name;
    }
};

// Tokens charged by every model step of one chat turn, shown under its reply.
// Turns the user started carry it on their turn_timing record. Turns started by
// a background task, a goal or another agent have no timing record (its presence
// means "a user turn ended"), so they store a message of their own.
struct TurnUsageSummary {
    std::string turn_id;
    std::string user_message_uuid; // Empty for turns the user did not start.
    std::int64_t completed_at_ms = 0;
    TokenUsage usage;
    std::vector<TurnUsageModel> models; // In order of first use.
};

inline constexpr const char* kTurnUsageMetadataKey = "turn_usage";

inline nlohmann::json encode_turn_usage(const TurnUsageSummary& summary) {
    nlohmann::json models = nlohmann::json::array();
    for (const auto& model : summary.models) {
        nlohmann::json entry{{"provider", model.provider}, {"model", model.model}};
        if (!model.name.empty()) entry["name"] = model.name;
        models.push_back(std::move(entry));
    }
    nlohmann::json value{
        {"turn_id", summary.turn_id},
        {"completed_at_ms", std::max<std::int64_t>(0, summary.completed_at_ms)},
        {"models", std::move(models)},
        {"prompt_tokens", summary.usage.prompt_tokens},
        {"completion_tokens", summary.usage.completion_tokens},
        {"total_tokens", summary.usage.total_tokens},
        {"cache_read_tokens", summary.usage.cache_read_tokens},
        {"cache_write_tokens", summary.usage.cache_write_tokens},
        {"reasoning_tokens", summary.usage.reasoning_tokens},
        // false: at least one step had no provider usage and was estimated.
        {"has_data", summary.usage.has_data},
    };
    if (!summary.user_message_uuid.empty()) {
        value["user_message_uuid"] = summary.user_message_uuid;
    }
    return value;
}

inline ChatMessage make_turn_usage_message(const TurnUsageSummary& summary,
                                           const std::string& timestamp) {
    ChatMessage msg;
    msg.role = "system";
    msg.content = "[Turn usage]";
    msg.timestamp = timestamp;
    msg.metadata = nlohmann::json{
        {"transcript_only", true},
        {kTurnUsageMetadataKey, encode_turn_usage(summary)},
    };
    return msg;
}

// The stand-alone record only; a turn_timing record that carries usage is still
// a timing record.
inline bool is_turn_usage_message(const ChatMessage& msg) {
    if (msg.role != "system" || !msg.metadata.is_object()) return false;
    const auto usage = msg.metadata.find(kTurnUsageMetadataKey);
    return usage != msg.metadata.end() && usage->is_object() &&
           !msg.metadata.contains("turn_timing");
}

} // namespace acecode

#pragma once

#include "llm/llm_provider.hpp"

#include <string>
#include <unordered_set>
#include <vector>

namespace acecode {

// Only model-facing copies are filtered. The transcript, attachment store and
// a fresh user submission of the same attachment keep the original image.
class FailedTurnImages {
public:
    explicit FailedTurnImages(const std::vector<ChatMessage>& transcript);
    explicit FailedTurnImages(const std::string& failed_turn_id);

    bool excludes(const ChatMessage& message) const;
    void omit_from(ChatMessage& message) const;

private:
    std::unordered_set<std::string> failed_;
};

} // namespace acecode

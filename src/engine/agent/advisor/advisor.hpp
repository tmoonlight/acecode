#pragma once

#include "llm/llm_provider.hpp"
#include "llm/tool_result.hpp"

#include <atomic>
#include <chrono>
#include <memory>

namespace acecode::agent {

// One instance per user turn. Serialized tool calls share the budget, including
// across compact/retry. Only the provider and owned input can outlive a call.
class AdvisorTurn {
public:
    AdvisorTurn(std::shared_ptr<LlmProvider> provider, std::string name, bool full_text,
                std::chrono::milliseconds timeout = std::chrono::seconds(60));

    ToolResult consult(const std::vector<ChatMessage>& context, const std::string& draft,
                       const std::string& session_id, const std::atomic<bool>& abort);

private:
    std::shared_ptr<LlmProvider> provider_; // Shared with the in-flight model request.
    std::string name_;
    bool full_text_;
    std::chrono::milliseconds timeout_;
    int calls_ = 0;
};

} // namespace acecode::agent

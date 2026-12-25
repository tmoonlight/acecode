#pragma once
#include "agent/callbacks_slot.hpp"

#include "agent/turn/turn_types.hpp"
#include "session/turn_usage.hpp"
#include <atomic>
#include <vector>

namespace acecode { struct AgentCallbacks; class EventDispatcher; class SessionManager; }
namespace acecode::agent {
class GoalRuntime;
struct TurnUsageRecord {
    TokenUsage aggregate;
    bool initialized = false;
    // Model of the step being requested; listed once its usage is charged, so a
    // step that never reached a model does not name one.
    TurnUsageModel step_model;
    std::vector<TurnUsageModel> models;

    void add(const TokenUsage& usage);
};

// Record first, publish second: worker recovery still sees charged usage when
// a callback, session writer or event consumer throws.
class TurnUsageAccountant {
public:
    TurnUsageAccountant(GoalRuntime& goal, CallbacksSlot& callbacks,
                        EventDispatcher& events, std::atomic<int>& context_tokens)
        : goal_(goal), callbacks_(callbacks), events_(events), context_tokens_(context_tokens) {}
    void accept(TurnUsageRecord& record, const TokenUsage& usage, SessionManager* session);
    TokenUsage estimate(TurnUsageRecord& record, const ChatResponse& response,
                        const ApiRequestBundle& bundle, SessionManager* session);
private:
    GoalRuntime& goal_;
    CallbacksSlot& callbacks_;
    EventDispatcher& events_;
    std::atomic<int>& context_tokens_;
};
} // namespace acecode::agent

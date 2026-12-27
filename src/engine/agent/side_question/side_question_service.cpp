#include "side_question_service.hpp"
#include "session/failed_turn_images.hpp"
#include "utils/encoding.hpp"
#include "utils/logger.hpp"
#include "utils/text.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace acecode::agent {

struct SideQuestionService::State {
    explicit State(ProviderAccessor accessor) : provider(std::move(accessor)) {}
    ProviderAccessor provider;
    std::mutex context_mu;
    std::vector<ChatMessage> context;
    bool published = false;
    std::atomic<bool> stopped{false};
    // In-flight requests, so stop_requests can cancel a multi-step tool loop
    // instead of join() waiting for every remaining model call.
    std::mutex requests_mu;
    std::vector<SideChatCancellation*> in_flight;
};

namespace {

// Registers one request's cancellation for its whole run. A request admitted
// after stop_requests is cancelled before it reaches the provider.
template <typename State>
class InFlightRequest {
public:
    InFlightRequest(State& state, SideChatCancellation& cancellation)
        : state_(state), cancellation_(cancellation) {
        std::lock_guard<std::mutex> lock(state_.requests_mu);
        state_.in_flight.push_back(&cancellation_);
        if (state_.stopped.load()) cancellation_.cancel();
    }
    ~InFlightRequest() {
        std::lock_guard<std::mutex> lock(state_.requests_mu);
        auto& requests = state_.in_flight;
        requests.erase(std::remove(requests.begin(), requests.end(), &cancellation_), requests.end());
    }
    InFlightRequest(const InFlightRequest&) = delete;
    InFlightRequest& operator=(const InFlightRequest&) = delete;

private:
    State& state_;
    SideChatCancellation& cancellation_;
};

const char* failure_name(SideQuestionStatus status) {
    switch (status) {
    case SideQuestionStatus::InvalidQuestion: return "invalid_question";
    case SideQuestionStatus::UnknownSession: return "unknown_session";
    case SideQuestionStatus::ContextNotReady: return "context_not_ready";
    case SideQuestionStatus::ProviderUnavailable: return "provider_unavailable";
    default: return "failed";
    }
}

// 侧边对话不进主会话记录,出了问题只有日志能查:失败和没答完就停下的都记一行。
class OutcomeLog {
public:
    OutcomeLog(const std::shared_ptr<LlmProvider>& provider, std::string conversation)
        : model_(provider ? provider->model() : std::string{}),
          conversation_(std::move(conversation)) {}
    void record(const SideChatResult& result) const {
        if (!result.cancelled && result.response.status == SideQuestionStatus::Ok) return;
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started_).count();
        const std::string details = " conversation=" + conversation_ + " model=" + model_ +
            " elapsed_ms=" + std::to_string(elapsed) +
            " answer_bytes=" + std::to_string(result.response.answer.size());
        if (result.cancelled) {
            LOG_INFO("[side-chat] stopped before finishing" + details);
            return;
        }
        LOG_WARN("[side-chat] request failed status=" +
                 std::string(failure_name(result.response.status)) +
                 (result.code.empty() ? std::string{} : " code=" + result.code) + details +
                 " error=" + truncate_utf8_prefix(result.response.error, 500));
    }

private:
    std::string model_;
    std::string conversation_;
    std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
};

} // namespace

SideQuestionService::SideQuestionService(ProviderAccessor provider)
    : state_(std::make_shared<State>(std::move(provider))) {}

SideQuestionService::~SideQuestionService() {
    stop_requests();
    join();
}

void SideQuestionService::stop_requests() {
    state_->stopped.store(true);
    std::lock_guard<std::mutex> lock(state_->requests_mu);
    for (auto* cancellation : state_->in_flight) cancellation->cancel();
}

void SideQuestionService::join() {
    callback_lifetime_.revoke();
    threads_.shutdown();
}

void SideQuestionService::publish(const std::vector<ChatMessage>& messages) {
    std::lock_guard<std::mutex> lock(state_->context_mu);
    state_->context = messages;
    state_->published = true;
}

void SideQuestionService::omit_failed_turn_images(const std::string& turn_id) {
    // A side question can arrive before the next main request replaces the snapshot.
    const FailedTurnImages failed_images(turn_id);
    std::lock_guard<std::mutex> lock(state_->context_mu);
    for (auto& message : state_->context) failed_images.omit_from(message);
}

bool SideQuestionService::has_context() const {
    std::lock_guard<std::mutex> lock(state_->context_mu);
    return state_->published;
}

std::vector<ChatMessage> SideQuestionService::snapshot() const {
    std::lock_guard<std::mutex> lock(state_->context_mu);
    return state_->context;
}

SideQuestionResult SideQuestionService::ask(const std::string& question,
                                            const SideChatToolset& tools) {
    return run_question(state_, question, tools);
}

SideQuestionResult SideQuestionService::run_question(
    const std::shared_ptr<State>& state, const std::string& question,
    const SideChatToolset& tools) {
    std::vector<ChatMessage> context;
    {
        std::lock_guard<std::mutex> lock(state->context_mu);
        context = state->context;
    }
    std::shared_ptr<LlmProvider> provider;
    if (state->provider) provider = state->provider();

    SideChatCancellation cancellation;
    InFlightRequest<State> registration(*state, cancellation);
    std::vector<std::string> tools_used;
    const OutcomeLog outcome(provider, "one-turn");
    auto chat = run_side_chat(std::move(provider), std::move(context), question, {},
                              cancellation, {}, tools, [&tools_used](const SideChatToolEvent& event) {
        if (event.status != "running") return;
        tools_used.push_back(event.target.empty() ? event.name : event.name + " " + event.target);
    });
    outcome.record(chat);
    SideQuestionResult result = std::move(chat.response);
    // One-turn answers are shown inline after "[/btw] ", so surrounding
    // whitespace from the stream is dropped (streaming side chat keeps it).
    result.answer = utils::trim_ascii_copy(result.answer);
    result.tools_used = std::move(tools_used);
    if (chat.cancelled) {
        // Only shutdown cancels a one-turn question; its callback is suppressed.
        result.status = SideQuestionStatus::Failed;
        result.error = "side question cancelled";
        result.answer.clear();
    }
    return result;
}

SideChatResult SideQuestionService::stream(
    const std::string& question,
    const std::vector<SideChatMessage>& history,
    SideChatCancellation& cancellation,
    const SideChatStreamCallback& callback,
    const SideChatToolset& tools,
    const SideChatToolCallback& on_tool,
    const SideChatInputOptions& input) {
    auto provider = input.provider_override ? input.provider_override : (state_->provider ? state_->provider() : nullptr);
    InFlightRequest<State> registration(*state_, cancellation);
    const OutcomeLog outcome(provider, input.conversation_key);
    auto result = run_side_chat(std::move(provider), snapshot(), question, history,
                                cancellation, callback, tools, on_tool, input);
    outcome.record(result);
    return result;
}

bool SideQuestionService::ask_async(std::string question, Callback callback,
                                    SideChatToolset tools) {
    if (state_->stopped.load()) return false;
    // State and the callback are owned by the request. The worker never captures
    // the facade or this service; joining cannot leave borrowed state behind.
    return threads_.spawn([state = state_, ref = callback_lifetime_.ref(*state_), question = std::move(question),
                           callback = std::move(callback), tools = std::move(tools)]() mutable {
        auto result = run_question(state, question, tools);
        ref.with([&](State& active) {
            if (!active.stopped.load() && callback) callback(std::move(result));
        });
    });
}

} // namespace acecode::agent

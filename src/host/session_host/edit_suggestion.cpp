#include "edit_suggestion.hpp"

#include "provider/copilot_provider.hpp"
#include "provider/model_resolver.hpp"
#include "provider/provider_factory.hpp"
#include "utils/abandonable_call.hpp"
#include "utils/joining_thread.hpp"
#include "utils/logger.hpp"

#include <atomic>
#include <chrono>
#include <memory>

namespace acecode {
namespace {

constexpr int kBudgetMs = 180000;

} // namespace

std::vector<ChatMessage> edit_messages(const char* instructions, const nlohmann::json& input) {
    ChatMessage system;
    system.role = "system";
    system.content = instructions;
    ChatMessage user;
    user.role = "user";
    user.content = input.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    return {std::move(system), std::move(user)};
}

std::shared_ptr<LlmProvider> default_edit_provider(const AppConfig& config) {
    const auto profile = resolve_effective_model(config, std::nullopt, std::nullopt);
    if (profile.model.empty()) return nullptr;
    auto provider = create_provider_from_entry(profile, &config);
    if (auto copilot = std::dynamic_pointer_cast<CopilotProvider>(provider)) copilot->try_silent_auth();
    return provider;
}

EditSuggestion suggest_edit(std::shared_ptr<LlmProvider> provider, std::vector<ChatMessage> messages) {
    if (!provider) return {{}, "no model is configured"};

    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    JoiningThread deadline([cancelled](StopToken token) {
        if (!token.wait_for(std::chrono::milliseconds(kBudgetMs))) cancelled->store(true);
    });
    const auto response = run_abandonable<ChatResponse>(
        [provider = std::move(provider), messages = std::move(messages), cancelled] {
            return provider->chat_with_options(messages, {}, ChatRequestOptions{}, cancelled.get());
        }, cancelled.get());
    deadline.request_stop();
    if (!response || cancelled->load()) return {{}, "the model did not answer in time"};
    if (response->provider_error.has_error() || response->finish_reason == "error") {
        const auto& message = response->provider_error.display_message;
        LOG_WARN("[edit-suggestion] failed: " + message);
        return {{}, message.empty() ? (response->content.empty() ? "the model request failed" : response->content) : message};
    }
    if (response->finish_reason == "length") return {{}, "the model's answer was cut off"};
    return {response->content, {}};
}

} // namespace acecode

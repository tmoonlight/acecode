#include "session_registry.hpp"
#include "advisor_command.hpp"
#include "session/system_notice.hpp"

namespace acecode {

std::optional<ModelProfile> SessionRegistry::advisor_profile_snapshot(const std::string& name) const {
    if (!deps_.config) return std::nullopt;
    std::shared_lock<std::shared_mutex> lock;
    if (deps_.config_mutex) lock = std::shared_lock<std::shared_mutex>(*deps_.config_mutex);
    return advisor_profile(*deps_.config, name);
}

BuiltinCommandResult SessionRegistry::execute_advisor_builtin(
    SessionEntry& entry, const BuiltinCommandRequest& request) {
    if (!entry.sm || !entry.loop) return {BuiltinCommandStatus::Failed, "session unavailable"};
    AppConfig config;
    if (deps_.config) {
        std::shared_lock<std::shared_mutex> lock;
        if (deps_.config_mutex) lock = std::shared_lock<std::shared_mutex>(*deps_.config_mutex);
        config.saved_models = deps_.config->saved_models;
        config.desktop_catalog = deps_.config->desktop_catalog;
    }
    const auto main = current_model_state(entry.id);
    auto result = run_advisor_command(*entry.sm, config, main ? main->provider : "", request.args);
    if (!result.ok) return {BuiltinCommandStatus::Failed, result.message};
    const auto choice = entry.sm->current_advisor();
    if (request.args.empty()) {
        entry.loop->emit_system_message(result.message,
            make_system_notice_metadata("advisor_status", {{"model", choice.model_name}}));
    } else {
        // A task created by /advisor may subscribe after the command finishes.
        // Save the notice for history replay, outside the model conversation.
        const auto code = choice.model_name.empty() ? "advisor_off" :
            choice.full_text ? "advisor_full" : "advisor_compact";
        entry.loop->emit_transcript_system_message(result.message,
            make_system_notice_metadata(code, {{"model", choice.model_name}}));
        entry.loop->events().emit(SessionEventKind::SessionUpdated,
            nlohmann::json{{"advisor_model", choice.model_name}, {"advisor_full_text", choice.full_text}});
    }
    return {BuiltinCommandStatus::Accepted, "ok"};
}

} // namespace acecode

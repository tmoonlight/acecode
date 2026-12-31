#include "advisor_command.hpp"
#include "utils/text.hpp"

namespace acecode {

std::optional<ModelProfile> advisor_profile(const AppConfig& config, const std::string& name) {
    for (const auto& profile : config.saved_models) {
        if (profile.name == name) {
            if (profile.provider != "codex") return profile;
            return std::nullopt;
        }
    }
    if (config.desktop_catalog) {
        for (const auto& profile : config.desktop_catalog->profiles) {
            if (profile.name == name && profile.provider != "codex") return profile;
        }
    }
    return std::nullopt;
}

AdvisorCommandResult run_advisor_command(SessionManager& session, const AppConfig& config,
                                         const std::string& main_provider, const std::string& args) {
    const auto input = utils::trim_ascii_copy(args);
    auto choice = session.current_advisor();
    if (!input.empty()) {
        choice = {};
        if (input != "off") {
            if (main_provider == "codex" || !session.current_parent_session_id().empty() ||
                session.current_channel_delegate().active()) {
                return {false, "This session cannot use an advisor."};
            }
            choice.full_text = input.rfind("--full ", 0) == 0;
            const bool compact = input.rfind("--compact ", 0) == 0;
            choice.model_name = utils::trim_ascii_copy(input.substr(choice.full_text ? 7 : compact ? 10 : 0));
            if (choice.model_name.empty() || !advisor_profile(config, choice.model_name)) {
                return {false, "Choose an available advisor model that supports tool-free chat."};
            }
        }
        if (!session.set_advisor(choice)) return {false, "Could not save the session advisor."};
        return {true, choice.model_name.empty() ? "已关闭顾问" : "开启顾问 " + choice.model_name};
    }
    std::string text = "Advisor: ";
    if (choice.model_name.empty()) text += "off";
    else {
        text += choice.model_name + (choice.full_text ? " (full text)" : " (compact)");
        if (!advisor_profile(config, choice.model_name) || main_provider == "codex") text += " (unavailable)";
    }
    text += "\n/advisor [--compact|--full] <model> | /advisor off\n"
            "Consultations send conversation text and tool results to that model and may cost extra.";
    for (const auto& model : config.saved_models) {
        if (model.provider != "codex") text += "\n  " + model.name + " (" + model.provider + ")";
    }
    if (config.desktop_catalog) {
        for (const auto& model : config.desktop_catalog->profiles) {
            if (model.provider != "codex") text += "\n  " + model.name + " (" + model.provider + ")";
        }
    }
    return {true, std::move(text)};
}

} // namespace acecode

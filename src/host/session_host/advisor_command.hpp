#pragma once

#include "config/config.hpp"
#include "session/session_manager.hpp"

namespace acecode {

struct AdvisorCommandResult {
    bool ok;
    std::string message;
};

AdvisorCommandResult run_advisor_command(SessionManager& session, const AppConfig& config,
                                         const std::string& main_provider, const std::string& args);
std::optional<ModelProfile> advisor_profile(const AppConfig& config, const std::string& name);

} // namespace acecode
